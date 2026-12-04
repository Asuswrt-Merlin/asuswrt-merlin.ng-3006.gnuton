# Add-ons WebUI specification (3006)
| | |
|---|---|
| **Status** | Review draft. Replaces the wireframe-only WebUI section of the Software Center design; not implementation-ready until the two open questions in section 15 resolve or are explicitly deferred in the phase-0 plan. |
| **Applies to** | 3006 default and ROG UI, v1 |
| **Depends on** | [Secure Software Center design](secure-software-center.md); [catalog and permission schema](catalog-schema.md) |
| **Normative** | Normative for navigation, screen behavior, states, consent, copy, accessibility, and localization. The main design remains normative for backend/security. |
| **Last updated** | 2026-12-04 |
## 1. Status and purpose
The earlier design had wireframes and bullets, not a product-grade screen
specification. This document defines navigation, global state, every v1 screen,
consent, Entware lifecycle, jobs, external packages, recovery, accessibility,
localization, copy, and wireframes. Navigation, curated-first ordering, raw-mode
gating, trust badges, and v1 UI scope are decided; open questions are details,
not reopenings. **Review test:** every screen has a safe default, a truthful
failure state, and a next action; no screen promises more than the manager can
deliver; copy must translate into the 24 non-English shipping locales plus
English. Implementation readiness also depends on the gate outcomes in the
[phase-0 plan](phase-0-plan.md).
## 2. Scope
### In scope
- **Add-ons** menu and five tabs on 3006 default and ROG; the 21 screens in
  section 5 with loading, empty, offline, action-required, disabled, and copy.
- Consent/destructive actions, external packages, advanced mode, deep links,
  back/forward, accessibility, localization, and copy.
### Non-goals
- Implementing 3004, TUF, BUSINESS, UI4, or GS; section 3.4 lists follow-ups.
- Custom repositories, catalog authoring, publisher management, store UI.
- A visual redesign; ROG styling still needs a visual pass.
- Backend, API, catalog schema, signing, and daemon behavior.
- Making raw Entware packages safe, transactional, or rollbackable.
- Third-party HTML/JS/CSS/fonts/SVG in the router origin; remote access.
- Ratings, reviews, telemetry, or recommendations.
### Product rules
1. **Curated first.** Raw packages require advanced mode, re-auth, and a warning
   that cannot be permanently dismissed.
2. **Tell the truth.** No Installed before commit, no Rolled back before
   rollback succeeds, no "verified" for raw packages.
3. **One decision per screen.** Secondary actions stay secondary.
4. **No dead ends.** Every error names what happened and offers a next action or
   diagnostics path.
5. **No third-party code in the router origin.** Native forms only; external
   UIs open in a new tab.
6. **Some failures need SSH.** Do not claim blanket WebUI recovery.
7. **HTTPS for mutations.** Over HTTP, Add-ons is read-only and offers an HTTPS
   link. Never send CSRF tokens, command bodies, or passwords over HTTP.
## 3. Navigation and page map
### 3.1 Top-level menu
Add **Add-ons**, index `menu_Addons`, immediately after **USB Application**
(`menu_APP`) and before **AiCloud**, in both v1 menu trees. Use the local
firmware sprite; no remote image.
```js
{
    menuName: "<#Addons_Menu#>", index: "menu_Addons",
    tab: [
        {url: "Apps_Addons.asp", tabName: "<#Addons_Tab_Discover#>"},
        {url: "Apps_Addons_Installed.asp", tabName: "<#Addons_Tab_Installed#>"},
        {url: "Apps_Addons_Updates.asp", tabName: "<#Addons_Tab_Updates#>"},
        {url: "Apps_Addons_Activity.asp", tabName: "<#Addons_Tab_Activity#>"},
        {url: "Apps_Addons_Settings.asp", tabName: "<#Addons_Tab_Settings#>"},
        {url: "NULL", tabName: "__INHERIT__"}
    ]
}
```
Use **Add-ons** in the UI, not "Software Center". English tab labels stay short:
Discover, Installed, Updates, Activity, Settings. Do not put live counts in
`tabName`; the menu tree is static. Counts belong in the status strip/headings.
### 3.2 Add-ons versus USB Application
They use different installers, records, and trust models, but they share the
same USB storage and `/opt` app folder. Use this in the Discover first-run
state and **Settings > About**:
> **USB Application** configures ASUS built-in apps that ship with the router,
> such as AiDisk, media server, Samba, FTP, and Download Master. **Add-ons**
> installs community and Entware software from the Merlin catalog. They use
> separate installers and records, so installing an add-on does not change your
> USB Application setup.
> **Storage:** USB Application's change-storage can repoint `/opt` and hide
> Add-ons data. Use **Add-ons > Settings > Change storage** instead. If Add-ons
> detects a different storage, it stops add-ons and asks you to re-adopt or
> change storage.
An optional one-line link from USB Application help is allowed but not required.
### 3.3 Tab pages and the exact-path model
Five separate thin ASP files:
| Path | Tab | Default view |
|---|---|---|
| `Apps_Addons.asp` | Discover | Curated catalog |
| `Apps_Addons_Installed.asp` | Installed | Installed inventory |
| `Apps_Addons_Updates.asp` | Updates | Available updates |
| `Apps_Addons_Activity.asp` | Activity | Active job, queue, history |
| `Apps_Addons_Settings.asp` | Settings | Settings sections |

`state.js` sets `current_url` to the pathname and selects a tab only when
`current_url === curMenu.tab[j].url`. Query strings are ignored by that
comparison, so `Apps_Addons.asp?view=detail` still highlights Discover. Every tab
must be a real page in the menu tree. Do **not** add a separate detail ASP absent
from the menu; `clickedItem.menu` would be unset and the shell would break.
Each ASP is a thin shell: standard head/menu/banner/footer, one empty
`<main id="addons-main" data-addons-page="...">`, shared `js/addons.js` and
`css/addons.css`, no catalog markup, no inline handlers, no shell. It loads
`appGet.cgi?hook=addons_state` plus at most one page hook. Catalog strings are
inserted as text or escaped HTML, never raw markup. Add-on icons are verified
PNGs from `addons_icon.cgi` with a category-icon fallback; no SVG or remote image.
### 3.4 Menu tree variants and gating
| Variant | Source | Selector | v1 |
|---|---|---|---|
| Default | `www/require/menuTrees/menuTree.js` | fallback in `www/Makefile` | Yes |
| ROG | `www/require/menuTrees/menuTree_ROG.js` | `RTCONFIG_ROG_UI=y` | Yes |
| TUF | `menuTree_TUF.js` | `RTCONFIG_TUF_UI=y`; 3004 also has `RTCONFIG_RT_TUF_UI` | No: menu, theme, contrast/focus, 1024 px/200% zoom. |
| BUSINESS/UI4 | `menuTree_BUSINESS.js` | `RTCONFIG_UI4=y` | No: menu, `business-white.css`, `webWrapper`, tab overflow. UI4 maps to BUSINESS today. |
| GS | `menuTree_GS.js` | `RTCONFIG_GS_UI=y` | No: menu after variant override, theme, contrast/mobile. |
| v4 | `menuTree_v4.js` | Not selected by Makefile | No: not a target until built/tested. |

Add the block to both v1 files and exclude `menu_Addons` in their
`exclude.menus()` logic when unavailable. Do **not** edit
`www/require/modules/menuTree.js`; the build replaces it with the selected
variant.

| Gate | Where | When false |
|---|---|---|
| `RTCONFIG_ADDONS` | SDK/target config and `www/Makefile` | No daemon, CGI, ASP/JS/CSS, or menu entries. |
| Runtime kill switch (`addons_enable`) | nvram, read by shell and CGI | Hide menu; direct URLs show "not available"; mutations return `E_UNSUPPORTED`. |
| Model/UI allowlist (`addons_support`) | support flags plus variant list | Hide menu; refuse direct routes. Only default and ROG are v1. |

Add `addons_support` through the existing support-flag mechanism and use it in
both v1 `menuTree` files' `exclude.menus()` so `menu_Addons` is removed when the
feature is unavailable. Hiding the menu is not a security boundary;
`addons.cgi` enforces the same gates.
ROG uses the same DOM/ASP; theme only in CSS. Test five tabs at 1024 px and 200%
zoom; allow the tab strip to scroll rather than clip. No ROG HTML in `tabName`.
### 3.5 Page map and deep links
All subviews are query-param views of the owning tab. v1 uses full-page
subviews, not drawers, so long consent text, zoom, focus, and deep links behave
consistently. Small confirmations may use a modal. In the table, `Installed.asp`, `Updates.asp`, `Activity.asp`, and `Settings.asp` omit the `Apps_Addons_` prefix.
| URL | Renders |
|---|---|
| `Apps_Addons.asp` | Discover |
| `...?view=detail&id=<id>` / `install&id=<id>&version=<v>` | Detail / install consent |
| `...?view=raw` / `raw-detail&package=<name>` / `raw-install&package=<name>&version=<v>` | Raw browse / detail / consent |
| `Installed.asp?view=detail&id=<id>&section=overview\|config\|logs` | Installed detail |
| `Installed.asp?view=remove&id=<id>` / `revocation` / `review` | Remove / revocation / needs review |
| `Updates.asp?view=update&id=<id>&version=<v>` | Update consent |
| `Activity.asp?view=job&job=<job-id>` | Job detail |
| `Settings.asp?view=setup&step=storage\|entware\|verify\|install` | Entware setup |
| `Settings.asp?view=adopt` / `conflict` / `recovery` / `advanced` | Adoption / conflict / recovery / advanced |
| `Settings.asp?view=safe-mode` / `diagnostics` / `entware-remove` / `storage` | Safe mode / bundle / remove Entware / change storage |

`view` is an allowlisted enum; unknown values render the default view with
"That page isn't available." Never echo unknown values. IDs, versions, package
names, and job IDs are validated on both sides. A deep link to consent renders
the review step: it never submits, skips re-auth, or treats query parameters as
consent. `from` is an allowlisted Back label, not a redirect. Never put catalog
text, permission names, or error messages in a URL.
### 3.6 Subview and history behavior
Open calls `history.pushState({addons:true, view, id})` and sets the document
title, e.g. "Transmission — Add-ons". Close calls `history.back()` when the
previous entry is an Add-ons state on the same page; on a direct load it
`replaceState`s to the canonical tab URL so the user does not leave the router.
`popstate` re-renders from the URL without refetching the catalog. Back from
consent restores scroll and discards choices; no mutation occurs. Tab switches
are full navigations; the job pill rehydrates from `addons_state`, not history.
Unsaved config and typed confirmation trigger a discard dialog before close,
section switch, or leave. Focus moves to the subview `<h1>` or error summary;
closing restores the invoker. bfcache pages refetch state on
`pageshow`/`visibilitychange` if older than 30 seconds.
### 3.7 External app interfaces
Never embed, proxy into the router origin, or inject scripts. Label **Open <name>
interface**; open a new tab with `rel="noopener noreferrer"`. First time per
add-on per session, warn: "You're leaving the router's interface. This page is
served by the add-on at <address>. It may have its own security and privacy
practices, and the router can't control it." Buttons: **Open interface** /
**Cancel**. If HTTP, add: "This interface isn't encrypted. Don't enter sensitive
information unless you trust the add-on and your network." Disable with "This
add-on didn't declare a Web interface" when absent. Never open automatically.
## 4. Global state model
### 4.1 Layers
| Layer | Answers | Placement | Persistence |
|---|---|---|---|
| **Status strip** | Is the system healthy? | Below tabs, above heading, every tab | Always; compact on subviews |
| **Job pill** | Is something changing now? | Fixed at viewport bottom | Until terminal and acknowledged/succeeded |
| **Action-required area** | What needs my decision? | Below page heading | Until resolved; security items cannot be dismissed |
| **Page banner** | What is different here? | Inside page, above section | Page-scoped |
| **Row state** | What is true for this object? | Row/card/detail header | Object-scoped |

One cause, one message at the highest applicable layer; no optimistic state;
cache is labelled ("Cached · 10:32"); color is never the only signal; global
must not become noisy.
### 4.2 Precedence and de-duplication
| Priority | Condition | Detail screen |
|---|---|---|
| P0 | Manager unavailable/restarting, rollback failed, critical revocation | Recovery/revocation |
| P1 | Storage missing/read-only/full, Entware conflict, interrupted job | Recovery/setup |
| P2 | Entware not set up, needs review, non-critical revocation, catalog expired/invalid, clock unsynchronized | Relevant screen |
| P3 | Disk low, catalog stale, update available, safe mode | Relevant tab |

The strip shows the highest system condition once. The action area shows up to
three cards, one per root cause. "3 add-ons need review" is one card. Critical
security/recovery items are never collapsed behind "Show more".
### 4.3 Status strip
Four slots plus an optional safe-mode chip: **System** ("Entware ready · 38.4 GB
free" → Settings > Entware), **Catalog** ("Catalog current · 10:32" → Settings >
Catalog), **Security** (hidden at zero; "1 revocation · 2 need review" →
Installed filtered), **Updates** ("Up to date" / "3 updates · 1 security" →
Updates), and **Safe mode** ("Paused" → Pause all). Each slot is a link/button
whose accessible name includes the full state. Below 768 px the strip wraps to
two rows; do not hide a security state in a horizontal scroller. Older than 60
seconds appends "· cached". Initial load says "Checking status…", never "Ready".
A hidden polite live region announces only a change in highest severity, at most
every 10 seconds. Clicking navigates; it never mutates.
### 4.4 Persistent job pill
Fixed bottom bar, 56 px, safe-area padded, on all tabs/subviews: operation,
add-on, state, step, progress, **View job**, and **Cancel** only when safe.
`role="status"`, polite. Determinate progress only from a real total; otherwise
indeterminate and "Downloading…". Never invent a percentage. **Cancel** appears
only when `cancel_safe=true`; clicking changes it to "Cancel requested" and
disables it; state becomes `cancelling`, not `cancelled`, until confirmed. If
unsafe, show "Cancel unavailable after changes start." Success remains 30
seconds, then collapses. Failure/rollback failure/interruption remain until the
job is opened or dismissed; the action card remains until resolved. Manager down
after three failed polls or `manager=unavailable`: "Job status unknown — manager
unavailable" + **Get help**. Do not keep the old step live, do not offer Cancel;
reconcile by job ID on return. Multiple tabs poll the same job; on `E_BUSY`, show
a banner and link to Activity. No active job means no pill and no reserved space.
### 4.5 Action-required area
Stacked cards, not a carousel. Each: severity icon, short title, one sentence of
impact, object/count, one primary action, **Details**, optional timestamp. Order:
rollback failed/manager down; critical revocation; interrupted job; storage
missing/full; Entware setup/conflict; needs review; non-critical revocation;
catalog/clock; disk low. Show at most three; the third may be "View all N
issues", but never hide P0/P1. No "Remind me later" for security, revocation,
rollback failure, or storage loss. No close X; a card disappears only when
resolved/completed. Do not repeat the title in a page banner. Examples: **Finish
setting up Entware** — "Add-ons can't install anything until Entware is set up on
USB storage." [Set up Entware]. **Transmission 4.0.6 was revoked** — "A critical
security issue was found. The service was stopped." [View alert].
### 4.6 Page banners
Inline, page-scoped: info, success, warning, danger. At most one per cause.
Danger uses `role="alert"`; success uses `role="status"`. Informational banners
may be dismissed for the session; security, revocation, storage-loss, and
rollback banners may not. A banner may link but does not duplicate the action
card's primary action. Field errors stay inline and are summarised at the top.
### 4.7 Canonical state vocabulary
| Domain | States |
|---|---|
| Manager | `ok` (Manager ready), `degraded` (Limited mode), `restarting`, `unavailable` (Manager unavailable), `unknown` |
| Storage | `ready`, `missing` (USB storage disconnected), `unsupported`, `read_only`, `low_space`, `full` |
| Entware | `not_set_up`, `setting_up`, `ready`, `degraded`, `conflict`, `repairing`, `removing` |
| Catalog | `fresh`, `stale`, `expired`, `unavailable`, `invalid`, `clock_untrusted` |
| Add-on | `running`, `stopped`, `starting`, `failed`, `needs_review`, `storage_offline`, `incompatible`, `revoked`, `external`, `not_installed`, `updating` |
| Job | `queued`, `running`, `cancelling`, `succeeded`, `failed`, `rolled_back`, `rollback_failed`, `interrupted`, `cancelled` |

`rolling_back` is a phase inside a non-terminal `failed` job, not a terminal
state. Show "Failed — rolling back" until `rolled_back` or `rollback_failed`.
### 4.8 Polling, cache, and session
On load: one `addons_state` call plus one page hook; never all tabs. Active job:
2 s visible, backoff 4/8/15/30 s on errors, jitter ≤500 ms. No job: state every
30 s; update checks follow the setting. Hidden tab: pause or 30 s; fetch
immediately on visibility. No overlapping requests; tag and ignore out-of-order
responses. Session expiry (HTML login page instead of JSON): stop polling, keep
job ID, show "Your session expired. Sign in again to continue." No generic
network error. Manager down: keep last snapshot/timestamp, disable mutations,
never clear the cache (an empty list looks like "nothing installed"). WAN
offline: installed/cached catalog works; new downloads and refresh are disabled.
Cached verified installs only if the manager confirms availability.
### 4.9 Multiple tabs and concurrent admins
One global queue. `E_BUSY` means the queue is full; a request that can queue
shows "Queued — position 2". Row actions disable while in flight and refresh
from the manager. If two admins act on one object, the later request queues or
returns a conflict: "This changed in another session. Reload to see the current
state." Activity names the requester; cancelling another admin's running job
requires confirmation that names them.
## 5. Screen inventory and state matrix
The page map in 3.5 is the inventory: Discover, Add-on detail, Install consent,
Installed, Installed detail, Updates, Update consent, Activity, Job detail,
Settings, Entware setup, Entware adoption, Download Master conflict, Recovery
center, Raw Entware, Advanced mode, Remove consent, Revocation alert, Needs
review, Pause all, Diagnostics. Every screen also handles 5.1 and lists unique
states.
### 5.1 Common disabled reasons
Manager unavailable: "The add-on manager isn't responding. Try again from
Recovery." Storage offline: "Reconnect the USB drive that holds Entware."
Entware missing: "Set up Entware before installing add-ons." Storage full: "Free
space on the USB drive first." Catalog expired/invalid: "Refresh the catalog
before changing add-ons." Clock unsynchronized: "The router clock isn't set. New
installs are paused until it syncs." Incompatible: "Not compatible with this
router's firmware or architecture." Revoked: "This version was revoked. Update
or remove it." External: "Installed outside Add-ons. Enable advanced mode to
manage it." Dependents: "Other packages depend on this. Remove them first."
Queue full: "Another operation is running. Try again when the queue has space."
Session expired: "Sign in again to continue." Gated: "Add-ons isn't available on
this router." HTTP session: "Open the router UI over HTTPS to install, update,
or remove software."

Put the reason next to the disabled action, not only in a tooltip. Prefer
`aria-disabled="true"` plus a reason over a native disabled button when keyboard
users need to discover why.
### 5.2 Discover — browse curated catalog and start install
- **Default.** Status strip, action cards, search, category filter, "Compatible only" on, featured/cards; curated only. "Advanced Entware packages" goes to Settings > Advanced when off, raw browse when on.
- **Loading / Empty.** Six skeleton cards, "Loading catalog…", filters disabled. No cache/network: "We couldn't load the catalog. Check your internet connection and try again." [Retry]. No results: "No add-ons match these filters." [Clear filters]. No Entware: browsable, install disabled with [Set up Entware].
- **Offline/error / Action required.** WAN offline with cache: "You're offline. Showing the last catalog from 10:32." Browse works; install/update disabled unless a verified cached artifact is confirmed. Manager down: read-only. Signature failure: no cards; "The catalog signature couldn't be verified. Nothing can be installed." [Retry] [Diagnostics]. Action: Entware setup, Download Master conflict, needs review, revocation, manager down, storage offline, catalog expired/invalid.
- **Actions / disabled / copy.** Primary Install or Set up Entware; secondary Details, search, filters, Refresh catalog. Disabled: already installed (show Open/Update), incompatible, no Entware, storage offline, disk full, manager down, catalog expired, revoked, gated, queue full (`E_BUSY`). Copy: "Curated add-ons are reviewed by Merlin for source, permissions, and removal behavior." "Looking for raw Entware packages? Turn on advanced mode. They are not reviewed by Merlin."
### 5.3 Add-on detail — evaluate trust before installing
- **Default.** Full-page subview, breadcrumb "Discover / Transmission". Header: icon, name, trust badge, version, publisher, category, license, size, updated; sticky action bar. Sections: Overview, Permissions, Dependencies, Changelog, Source; "What will change" and data location.
- **Loading / Empty.** Skeleton header/sections; Back works immediately. Unknown ID: "This add-on isn't in the current catalog." [Back to Discover] [Refresh catalog].
- **Offline/error / Action required.** Cached detail with timestamp; install disabled if manifest/artifact can't be verified. Revoked/incompatible stays readable with a danger banner. Action: new high-risk permission, root/WAN, needs review, revocation, update, dependency conflict.
- **Actions / disabled / copy.** Primary Install or Update; secondary Back, View source, View changelog; installed: Open or Manage. Disabled: as Discover, plus dependency conflict, revoked/incompatible version, missing signed manifest; always show the reason. Copy: "Installing this add-on will make these changes." "Runs a background service as a dedicated user." "Data is stored in the Add-ons data directory (for example `/opt/addons/data/merlin.transmission/`)."
### 5.4 Install consent — review permissions before install
- **Default.** Full-page. Summary (name, version, trust, download size, disk impact, time), "What will happen", permissions, firewall/DNS preview, dependencies, retention, warnings, sticky [Install] [Cancel]. High-risk items show re-auth and typed confirmation inline.
- **Loading / Empty.** "Preparing permission review…" skeleton; footer disabled as "Loading review". Version disappeared: "This version is no longer available." [Back to detail].
- **Offline/error / Action required.** Artifact not cached and offline: "Connect to the internet to download this add-on." Preflight failure shows the failing check and keeps the review. Manifest expired while open: revalidate on submit and show the change. Action: new permissions, WAN, root, firewall/DNS changes, dependency upgrade, re-auth, typed confirmation, disk warning.
- **Actions / disabled / copy.** Primary Install; secondary Cancel; tertiary View full permissions, View dependency details. Disabled: manager down, storage offline, Entware missing, disk full, incompatible, revoked, catalog expired, queue full, re-auth incomplete, typed phrase mismatch, acknowledgement unchecked. Copy: "You're about to install Transmission 4.0.6. Review what it can access before continuing." "You can close this page after the job starts."
### 5.5 Installed — inventory and service lifecycle
- **Default.** "Installed", filters All/Add-ons/Dependencies/External, search. Table: Name, Version, Status, Auto-start, Size, Actions. Add-ons first; managed dependencies and external packages grouped. "3 updates available" goes to Updates.
- **Loading / Empty.** Skeleton rows; status "Checking…", not "Stopped". No Entware: "Add-ons isn't set up yet" [Set up Entware]. Entware ready: "Nothing installed yet" [Browse add-ons]. Only external: "No curated add-ons installed" plus the External group.
- **Offline/error / Action required.** Manager down: cached inventory, "Status unknown", banner. Storage offline: managed rows "Storage offline"; file actions disabled. Corrupt state: last known list plus Recovery link. Action: needs review, revoked, failed service, storage offline, update, interrupted job.
- **Actions / disabled / copy.** Primary Open (running service), otherwise Start or Details; secondary Stop, Restart, Update, Remove, Logs. Disabled: External (update/remove/auto-start locked), manager down, storage offline, active job on same add-on, reverse dependents, critical revoked (start disabled; update/remove allowed), gated. Copy: "Managed dependencies are installed and removed with their add-on." "External packages were installed by amtm or the command line. They're visible but locked."
### 5.6 Installed detail — configuration, service, and logs
- **Default.** Header: status, version, trust, service state, auto-start, size, installed date. In-page ARIA tabs: Overview, Configuration, Logs. Sticky primary action per tab: Save changes, Start, or Restart.
- **Loading / Empty.** Header from list; tab skeleton. No config schema: "This add-on doesn't provide native settings." plus external UI link if declared. No logs: "No log entries yet." Service stopped: explain why.
- **Offline/error / Action required.** Manager down: read-only, actions disabled, "Status unknown". Storage offline: config/logs unavailable; don't present stale logs as current. Validation error: summary and inline errors, preserve values. Action: restart required after save, failed service, crash loop, permission change, storage missing, revoked.
- **Actions / disabled / copy.** Primary Save changes / Start / Restart; secondary Stop, Update, Remove, Open interface, Download log, Copy diagnostics; tertiary Reset to defaults (confirm). Disabled: manager down, storage offline, add-on busy, read-only config, invalid form, external, service action not declared. Copy: "Some changes need a restart." "Logs are sanitized; passwords and tokens are removed."
### 5.7 Updates — security-first update review
- **Default.** Last checked, auto-update policy, eligible count. Sections: Security updates, Add-on updates, Manual review, Not included. Rows: current → new, size, trust, compatibility, changelog summary, manual-only badge.
- **Loading / Empty.** "Checking for updates…" skeleton; don't show "Up to date" early. "Everything is up to date." plus last checked and [Check again]. Stale catalog: "We can't check for updates right now" with reason and Retry.
- **Offline/error / Action required.** Last known updates with timestamp; Check/Update disabled with "Connect to the internet to check/download." Manager down: read-only. Action: security update, needs review, incompatible, revoked, manual-only, new high-risk permission.
- **Actions / disabled / copy.** Primary Update all eligible (N) or row Update; secondary View changelog, Check for updates, Update settings; tertiary expand Not included. Disabled: raw/external excluded with explanation, major/manual-only excluded from Update all, incompatible, revoked, manager down, storage offline, queue full, no network. Copy: "Security updates are listed first. Update all doesn't include raw Entware packages, major-version changes, or add-ons marked manual update only."
### 5.8 Update consent — review permission and dependency deltas
- **Default.** Same anatomy as Install consent, plus current → new, changelog, permission delta (Added/Removed/Unchanged), dependency changes, disk delta, restart impact, rollback scope. Shared-dependency and raw caveats explicit.
- **Loading / Empty.** "Comparing versions…" skeleton; footer disabled until delta ready. No update: "This add-on is already up to date." [Back].
- **Offline/error / Action required.** Artifact unavailable: "This update can't be downloaded right now." Preflight failure shows the check. Version changed while open: refetch and show the new delta; never apply old consent. Action: new high-risk permission, root/WAN change, shared dependency upgrade, major-version warning, re-auth, typed confirmation.
- **Actions / disabled / copy.** Primary Update; secondary Cancel, View changelog, View dependency details. Disabled: as Install consent, plus "new permission not reviewed", dependency conflict, incompatible update. Copy: "This update adds permission to open a LAN port. Review it before continuing." "Shared dependency changes are not rolled back. If the update fails, add-on files are restored, but shared packages may stay changed."
### 5.9 Activity — active job, queue, and history
- **Default.** Active job card with steps, elapsed, Cancel if safe, View job. Queue with positions. History: time, action, add-on, version, result, duration, user/IP; filters and pagination.
- **Loading / Empty.** Skeleton for active job and history. "No activity yet. Installs, updates, and removals appear here." [Browse add-ons]. No active job: hide the card.
- **Offline/error / Action required.** Manager down: "Activity is unavailable while the manager is down." Cached last snapshot, timestamp, no actions. Interrupted: danger banner + Open recovery. Action: interrupted, rollback failed, failed service, queued job needing attention.
- **Actions / disabled / copy.** Primary View job or Cancel when safe; secondary Download log, Copy diagnostics, filters. Disabled: cancel not at a safe point, log download when manager/storage down, retry only terminal jobs. Copy: "Jobs continue if you close this page." "Cancellation is available only at safe points. Once files start changing, the job must finish or roll back."
### 5.10 Job detail — step progress and failure recovery
- **Default.** Header: operation, add-on, version, requester, start, state, elapsed. Steps: Queued, Prepare, Download, Verify, Compatibility, Backup, Apply, Configure, Start, Health check, Finish. Log tail with Follow and Download log.
- **Loading / Empty.** Header + "Loading job…" skeleton. Unknown: "This job isn't available. It may have expired." [Back to Activity]. Queued: "Waiting for the current job to finish." No log: "The job hasn't produced output yet."
- **Offline/error / Action required.** Manager down: "Status unknown — manager unavailable", last step/timestamp, no actions. Interrupted: explain stop and review. Rollback failed: red panel; no retry. Action: cancel at a safe point, retry terminal failure, review interrupted, open recovery, export diagnostics.
- **Actions / disabled / copy.** Primary Cancel when safe; otherwise Retry (terminal failure) or Open recovery (rollback failure/interruption); secondary Download log, Copy diagnostics, Back. Disabled: cancel after changes, retry while running, retry after rollback failure, retry when manager down, rollback if no snapshot. Copy: "This job failed while applying files. The previous version was restored." "Automatic rollback didn't finish. Don't retry. Export diagnostics and follow the recovery steps." "The router restarted before this job finished. Review the add-on before starting it again."
### 5.11 Settings — policy, storage, and safety
- **Default.** Section cards: Updates; Advanced mode; Entware; Network exposure; Startup and safe mode; Catalog; Diagnostics; About. Each saves independently; no page-wide Save. Values and timestamps visible.
- **Loading / Empty.** Skeleton values; controls disabled. Never render a toggle as "off" before the real value arrives. Never run: "Add-ons hasn't finished starting" [Retry] [Diagnostics].
- **Offline/error / Action required.** Cached settings read-only; Save disabled with reason. Manager down: Entware/advanced/safe-mode actions disabled. Invalid value: inline + section summary. Action: Entware setup/repair, storage missing, catalog invalid, safe mode on, advanced mode on, beta channel.
- **Actions / disabled / copy.** Primary per section: Save, Set up Entware, Repair, Enable advanced mode, Pause all add-ons, Export diagnostics; secondary Change storage, Remove Entware, Refresh catalog, View key fingerprint. Network exposure (`allow_wan_exposure`, default off) requires re-auth + typed `ALLOW`; it only permits WAN rules, never bypasses per-add-on consent. Disabled: manager down, storage offline, active job, invalid form, re-auth required, gated; destructive actions need a matching typed phrase. Copy: "Settings are saved per section." "Advanced mode reveals raw Entware packages. They are not reviewed by Merlin and are not rolled back." "WAN exposure is off by default. Turning it on does not open any port; each add-on still needs its own permission and confirmation."
### 5.12 Entware setup wizard — install bootstrap on USB
- **Default.** Four steps: Storage, Entware, Verify, Install. Step 1 lists disks with label, device, mount, filesystem, free space, eligibility. Acknowledge required; Continue disabled until valid.
- **Loading / Empty.** "Scanning USB storage…" skeleton; don't show "No USB" early. No USB: "Connect a USB drive formatted as ext4, then refresh." [Refresh]. No eligible disk: list each with reason (exFAT, NTFS, read-only, too small); no install button. Existing ext3 disks are offered through adoption, not new setup.
- **Offline/error / Action required.** No internet: bootstrap can't download; [Retry], keep selection. Clock invalid: block. Signature/hash failure: stop, show details, don't execute. Disk full: failed step + recovery. Action: select disk, acknowledge write warning, resolve Download Master conflict, reconnect storage, sync clock, retry failed bootstrap.
- **Actions / disabled / copy.** Primary Continue / Install Entware; secondary Back, Refresh, Use an existing installation (adoption); tertiary View details. Disabled: no eligible ext4 disk, <1 GiB free, read-only, unsupported fs, Download Master conflict, no network, clock invalid, manager down, active job, acknowledgement unchecked. Copy: "Entware needs an ext4 USB drive with at least 1 GiB free. 2 GiB or more is recommended. Existing ext3 installations can be adopted, but new setup uses ext4. The installer writes to this drive; back up important files first." "You can close this page after the install starts."
### 5.13 Entware adoption — preserve an existing installation
- **Default.** Detected version, mount, fs, free space, package count, amtm/Diversion presence, packages that will be external. Explains what changes and doesn't. Acknowledge enables Adopt.
- **Loading / Empty.** "Inspecting the existing installation…" skeleton. No existing: "We didn't find an Entware installation on this drive." [Set up new Entware] [Rescan].
- **Offline/error / Action required.** Scan failed: reason, [Rescan], diagnostics. State mismatch (JFFS reset, `/opt` present): packages become external/unknown and are never auto-deleted. Action: acknowledge external classification, resolve Download Master, reconnect storage, repair inconsistent package DB.
- **Actions / disabled / copy.** Primary Adopt Entware; secondary Rescan, Cancel; tertiary View package list, View details. Disabled: no existing, unsupported fs, Download Master conflict, manager down, active job, unsupported Entware version, unreadable opkg database. Copy: "Adoption doesn't reinstall or delete packages. Existing packages stay external and locked until you explicitly manage them in advanced mode."
### 5.14 Download Master conflict — explain and refuse unsafe removal
- **Default.** Detected indicators (e.g. `/opt/lib/ipkg`, `downloadmaster.control`, `apps_dev`) and a plain explanation. Primary safe action: Keep Download Master; secondary Open Download Master, Rescan.
- **Loading / Empty.** "Checking for Download Master…" skeleton. No conflict: "No Download Master conflict found." Continue/Back.
- **Offline/error / Action required.** Partial detection: "We can't safely tell whether Download Master is using this drive." No install; Rescan/diagnostics. Action: remove Download Master manually, choose another drive, or cancel.
- **Actions / disabled / copy.** Primary Keep Download Master (cancel setup); secondary Open Download Master, Rescan. No "Delete and continue". Disabled: install always disabled during conflict; no override. Copy: "Download Master uses /opt, so Add-ons can't install Entware on this drive. Remove Download Master from USB Application first. This screen doesn't delete it or your files."
### 5.15 Recovery center — capabilities and safe next actions
- **Default.** Active and Resolved groups. Each card: severity, title, what happened, what changed, what to do, primary action, Details, timestamp. Capability note explains manager-down limits.
- **Loading / Empty.** "Checking recovery state…" skeleton. "No recovery actions needed." Health summary: manager, storage, Entware, catalog, last job.
- **Offline/error / Action required.** Manager down: limited mode, cached snapshot with timestamp, mutations disabled. Diagnostics if `httpd` can read the last bundle; otherwise CLI. Corrupt state: preserve files, no destructive default. Action: rollback failed, interrupted job, storage offline, state corrupt, Entware broken, JFFS full, manager crash loop.
- **Actions / disabled / copy.** Per issue, one primary: Retry connection, Retry job, Reconnect storage, Repair Entware, Open job, Export diagnostics, Reset manager state; secondary Copy CLI instructions, View log, Back. Reset manager state is under Advanced recovery, requires re-auth + typed `RESET`, stops managed services, removes or reports manager-owned firewall/DNS rules, and never deletes packages or data. Disabled: manager down for mutations, retry after rollback failure, reset during a job, actions needing offline storage. Copy: "Some problems can be fixed here. A crashed manager, a failed rollback, or a damaged filesystem may need SSH." "Resetting manager state doesn't delete your packages or data, but it stops managed services, removes or reports Add-ons firewall/DNS rules, and loses anti-rollback serials, key-rotation and revocation state, audit history, and external-package classification. Re-adoption is required."
### 5.16 Raw Entware — browse, detail, and consent
- **Browse default.** Only with advanced mode; if off, show the enable screen and do not load metadata. Persistent warning: "Unverified Entware packages. Not reviewed by Merlin. No rollback." Search, table (name, version, size, status), Refresh package list. Installed rows show ownership: manager-installed raw packages allow per-package Update/Remove; external ones stay locked.
- **Browse loading / empty / offline.** "Refreshing package list…" skeleton. No metadata: "No package list yet" [Refresh]. No results: "No packages match this search." Cached list with timestamp; refresh disabled. Invalid/unsigned metadata: no installs. Manager down: read-only. Action: advanced off, metadata stale, denylisted, dependency conflict, disk full.
- **Detail / install consent.** Detail: name, version, size, source feed, "Unverified Entware package", installed state; warning: root maintainer scripts, no rollback, no service management, no auto-update. Primary Install unverified package; if installed by Add-ons, per-package Update/Remove with the same warning; if installed externally, Manage external package. Consent: same as curated but no permission review; replace it with "This package doesn't declare permissions. Its scripts can do anything root can do." Detail/consent loading shows a skeleton; unknown/removed package shows "This package isn't available"; offline or metadata failure disables install with the reason. Show size, disk, dependency changes, exact name/version; require advanced mode, re-auth, typed `RAW`.
- **Actions / disabled / copy.** Primary Install unverified package; secondary Cancel. Disabled: advanced off, manager down, storage offline, disk full, denylisted, dependency conflict, queue full, typed phrase mismatch, re-auth missing, or the `.ipk` installs `/opt/etc/init.d/S*` or unsafe setuid/capability files. Copy: "This package is not reviewed by Merlin. Its install scripts run as root and can change anything on the router. There is no rollback. Only continue if you trust the package source."
### 5.17 Advanced mode — enable raw package management
- **Default.** Full-page explanation: what becomes visible, what stays the same, risks, and what "unverified" means. Acknowledge checkbox + re-auth; primary disabled until both complete.
- **Loading / Empty.** "Checking administrator session…" skeleton. Not applicable.
- **Offline/error / Action required.** Re-auth needs HTTPS and a reachable manager. HTTP admin UI: "Password confirmation requires HTTPS. Open the router UI over HTTPS or use the command line." Never send the password over HTTP. Rate-limit/lockout copy. Action: acknowledge risk, re-authenticate, resolve HTTPS requirement, wait out rate limit.
- **Actions / disabled / copy.** Primary Enable advanced mode; secondary Cancel, Learn more; already on: Turn off advanced mode (confirm; does not remove packages). Disabled: not admin, HTTP session, manager down, re-auth failed, acknowledgement unchecked, rate limited. Copy: "Advanced mode shows raw Entware packages. They are not reviewed by Merlin, can run root scripts, and are not rolled back. You'll confirm your password again before installing one."
### 5.18 Remove consent — data retention and dependents
- **Default.** Header: add-on, version, status. "What will be removed": service, release files, firewall/DNS rules, autostart. "What will be kept": data path/size, backups, audit record. Keep data selected by default; optional config backup; dependency impact list.
- **Loading / Empty.** "Checking dependencies…" skeleton; primary disabled until done. Already removed: "This add-on isn't installed." [Back].
- **Offline/error / Action required.** Manager down/storage offline: disabled; files can't be changed safely. Missing files: offer Repair or diagnostics, not forced removal. Action: reverse dependents, external dependents, purge confirmation, re-auth for purge, backup size warning.
- **Actions / disabled / copy.** Primary Remove and keep data; secondary Remove and delete data (danger, typed `DELETE`, re-auth), Cancel, Create backup. Disabled: reverse dependents, external dependents, active job, manager down, storage offline, unreadable data path, typed phrase mismatch. Copy: "Removing Transmission stops its service and removes its program files. Your downloads in the Add-ons data directory (for example `/opt/addons/data/merlin.transmission/`) are kept." "Deleting data can't be undone."
### 5.19 Revocation alert — explain and act on a revoked version
- **Default.** Full-page from the action card or Installed row. Severity, affected version, reason, fixed version, default action. Critical: if the manager is available the service is stopped and start is disabled; if the manager is down, the alert says it cannot stop the service and gives CLI instructions. Non-critical: affected version install blocked; existing use allowed with a warning; low/medium allow an update to the fixed version, high blocks updating the affected version but allows the fixed version.
- **Loading / Empty.** "Loading security notice…" skeleton. No active revocation: "This notice is no longer active." [Back].
- **Offline/error / Action required.** Last signed feed with timestamp; if stale, say so and keep the block. Manager down: read-only, show recommended CLI action. Action: update to fixed version, stop service (critical), remove, or acknowledge a non-critical warning.
- **Actions / disabled / copy.** Primary Update to <fixed version> if available; otherwise Remove add-on (critical) or Keep with warning (non-critical); secondary View details, Copy diagnostics, Back. Disabled: no fixed version and critical, manager down, storage offline, incompatible update. Copy: "Merlin revoked Transmission 4.0.6. It has a critical security issue. The service was stopped. Your data wasn't deleted."
### 5.20 Needs review — re-confirm after firmware upgrade
- **Default.** Full-page list of add-ons needing review. Each explains why: firmware, ABI, libc, model, or manager API. Expansion shows old/new fingerprint. Per-add-on Review; bulk Review all compatible only if every item is compatible and no high-risk permission changed.
- **Loading / Empty.** "Checking compatibility…" skeleton. "No add-ons need review." [Back].
- **Offline/error / Action required.** `needs_review` is local and works offline. If verification can't run, keep items stopped: "We can't verify this add-on yet." Manager down: read-only. Action: review each add-on, keep disabled, roll back, or remove.
- **Actions / disabled / copy.** Primary Review and enable (compatible); secondary Keep disabled, Roll back, Remove, Export diagnostics; bulk Review all compatible. Disabled: incompatible fingerprint, revoked, manager down, storage offline, high-risk permission delta not reviewed. Copy: "This firmware changed the add-on compatibility fingerprint. Add-ons are stopped and won't auto-start until you review them." "Your data and settings are unchanged."
### 5.21 Pause all — safe mode without uninstalling
- **Default.** Explains what stops (managed services, manager-owned firewall/DNS rules, autostart), what doesn't (files/data, external packages not managed by Add-ons), and affected count. Primary Pause all add-ons with confirmation. Active: "Paused", primary Resume all.
- **Loading / Empty.** "Checking services…" skeleton. "No add-on services are running." [Back]; still allow safe mode to block start after boot.
- **Offline/error / Action required.** Manager down: cannot pause/resume; services may still run; CLI instructions. Storage offline: services already stopped; only boot policy changes. Action: confirm pause, resolve active job, resume after maintenance.
- **Actions / disabled / copy.** Primary Pause all add-ons / Resume all; secondary Cancel, View details. Disabled: manager down, active job after changes start, no permission, gated. Copy: "Pausing stops all managed add-on services and removes their manager-owned firewall and DNS rules. It doesn't uninstall anything or delete your data. External packages, and raw software that starts outside the manager, may keep running." Adopted Entware `rc.unslung` services and ASUS ipkg apps are not supervised by Add-ons; Pause all must not claim to stop them.
### 5.22 Diagnostics — redacted support bundle
- **Default.** Contents: firmware/model, manager version, state schema, catalog serial, sanitized job logs, installed manifests, redacted config. Excludes passwords, Wi-Fi keys, tokens, private keys, client IPs, and session identifiers. Limit: 10 MiB or 60 seconds, whichever comes first. Download support bundle; Copy summary.
- **Loading / Empty.** "Preparing support bundle…" with progress if slow. No logs: bundle still has state/versions; label "Limited — no job logs".
- **Offline/error / Action required.** Manager down: limited cached bundle, clearly labelled. Generation failure: reason + CLI fallback. Action: generate, regenerate after failure, copy CLI instructions.
- **Actions / disabled / copy.** Primary Download support bundle; secondary Copy summary, Refresh, Back. Disabled: generation running, no readable state and no manager (show CLI), download endpoint unavailable. Copy: "The bundle never contains passwords, Wi-Fi keys, session tokens, or private keys. Review it before sharing."
## 6. Consent flow
Every install, update, remove, raw install, advanced-mode enable, and destructive
storage action uses this order: what will happen; what will change (version,
size, disk, service, autostart, data path); permission/capability review; impact
(dependencies, firewall, DNS, WAN, shared packages); what is kept; confirmation;
one primary action. The footer stays visible; the primary action stays disabled
until every required review is complete.
**Permission review.** The UI maps directly to the schema's `risk`/`consent`
fields; there is no UI-only classification:
`low`/`none` -> Standard; `medium`/`install` -> Elevated (amber);
`high`/`step_up` -> High (red, warning, re-auth + typed `ALLOW`);
`critical`/`step_up` -> Critical (red, strongest warning, re-auth + typed
`ALLOW`); `opt_in` -> separate unchecked Opt-in row (for example telemetry).
`network.outbound` is disclosure only; the UI must not imply egress filtering.
`usb` is Elevated. Unknown ID = red "Unknown permission", blocking. Each row has
a plain label, a smaller technical scope, and "What this means". Never show only
raw IDs; unknown required permissions block install. Label enforced vs declared:
manager-owned firewall/DNS, UID separation, and root are enforced; LAN bind,
outbound traffic, and storage access are disclosed permissions unless the
manager implements per-UID enforcement. Do not imply stronger control than the
backend provides.
**Delta.** Added (re-consent; high-risk adds re-auth + typed `ALLOW`), Removed
(informational), Unchanged (collapsed with count). A newer permission model than
the UI supports blocks: "This update uses a newer permission model. Update the
firmware or manage it from the command line." If nothing changed: "This update
doesn't add or remove permissions."
**Re-auth.** After review, before mutation, inline. No browser `prompt()`, Basic
auth, or separate login that loses the review. Never prefill/store the password;
never send it over HTTP. Grant a five-minute operation-scoped window with
"Confirmed 1 minute ago". Raw installs and external manage always require a
fresh confirmation even inside that window. Rate-limit
and show lockout time. Re-auth does not replace CSRF.
**Typed confirmation.** ASCII, uppercase, untranslated token; translated
instruction. Root/WAN `ALLOW`; raw `RAW`; external manage `MANAGE`; delete data
`DELETE`; remove Entware `REMOVE ENTWARE`; reset manager state `RESET`. Show in
`<code>`; exact match (case-insensitive acceptable); clear on failure; never
prefill. A checkbox is not a substitute for destructive typed confirmation.
**Retention/dependencies.** Remove defaults to keep data, showing path/size.
Purge is separate with typed `DELETE` + re-auth and "This can't be undone."
Offer a config backup when settings exist; show size. List dependencies as
Private or Shared; shared changes warn "Other Entware packages may use this. It
isn't rolled back." Before removal check reverse dependencies across managed and
external packages; block if any and list them. Never auto-remove dependents or
external packages. Keep audit/consent records after removal.
**Firewall/DNS preview.** Typed, not editable: Type / Rule / Scope / Purpose.
Example: Firewall TCP 9091, LAN only, IPv4, Web interface. WAN rows highlighted
with the WAN warning. If nothing changes: "This add-on doesn't change firewall or
DNS settings." Conflicts/reserved ports are blocking preflight errors with the
owner. The browser never supplies rule text; the preview comes from the signed
manifest.
**WAN/root warnings.** Persistent, non-dismissible, paired with re-auth + typed
`ALLOW`. WAN: "This add-on can be reached from the internet on port 51413.
Anyone who finds it can attempt to connect. Only continue if you understand the
risk." Root: "This add-on's installer or service runs as root. A flaw in it could
compromise the router. This is allowed only for reviewed catalog add-ons." Raw
uses the stronger unknown-code warning.
**Submit/revalidation.** Send the operation with version and idempotency key. The
manager revalidates signature, expiry, serial, revocation, hash,
firmware/model/arch/ABI, storage/disk/JFFS, dependency closure, and that consent
matches the manifest hash. If anything changed, show it and ask again; never
auto-retry old consent. If queued, show "Queued — position N", not "Installing".
Record operation, add-on, version, permission-set hash, manifest hash, user,
time, and confirmation method. Activity shows operation/result; sensitive detail
stays in audit. This is an operational record, not a legal claim.
## 7. Entware lifecycle
```text
absent → scanning → no_storage | unsupported | conflict | ready_to_install | existing
ready_to_install → installing → verifying → ready | failed
existing → adoption_review → adopting → ready | failed
ready → repairing → ready | failed
ready → changing_storage → ready | failed
ready → removing → absent
```

`ready` requires a validated POSIX mount, working opkg, and readable package DB.
`degraded` means the manager is up but one is missing; read-only except repair,
reconnect, diagnostics. Never show cached `ready` after storage disappears; mark
storage offline first.
**Service ownership.** Curated services are manager-supervised and are not
registered in `/opt/etc/init.d`; a curated bundle that tries to install `S*`
there is rejected. ASUS ipkg apps keep their `app_init_run.sh` path. Adopted
Entware services start through `/opt/etc/init.d/rc.unslung` or user
`post-mount`/`services-start` scripts, keep running, and are labelled
external/not supervised. Raw packages that declare `S*` are blocked in v1.
This avoids breaking adopted amtm/Diversion services.
**Storage picker.** List local block-mounted writable disks: label, device,
mount, fs, free, eligibility. New Entware bootstrap requires **ext4**. Existing
**ext3** may be adopted with a warning; it is not offered for new installs.
Reject vfat, NTFS, exFAT, tmpfs, rootfs, read-only, and network shares with a
specific reason. No formatting. Minimum **1 GiB after bootstrap**; warn below
**2 GiB**; preflight also needs about twice the artifact size plus 256 MiB.
Check inodes. Remember by UUID/label, not device node; if absent, say so and do
not fall back silently. One storage location; changing is explicit.
**Setup.** 1) Storage select/acknowledge, no write. 2) Entware check: none,
existing (adoption), or Download Master conflict. 3) Verify bootstrap: signature,
SHA-256, architecture, size, disk. 4) Install: journal, signed bootstrap,
initialize opkg, verify, commit. The install is a manager job, not a browser
operation. Show steps + pill. Never pipe a remote installer to a shell; if `/opt` holds unknown non-Entware data, stop and require explicit typed confirmation before writing.
**Adoption.** Detect version, opkg, package DB, amtm, Diversion, packages. Import
as **external/unmanaged**; do not reinstall, upgrade, remove, or modify startup
scripts/firewall/DNS. Record findings. If manager state was lost but `/opt`
exists, classify everything as external/unknown and offer adoption; never treat
unknown as safe to delete. Warn that amtm/opkg must not run concurrently; the
shared lock is best-effort where amtm doesn't honor it.
**Download Master.** Detect all known indicators, not only `/opt/lib/ipkg`.
Refuse install and explain. Offer Keep Download Master, Open Download Master,
Rescan. Never delete Download Master or its data here.
**Repair/remove/change storage.** Repair checks mount, permissions,
manager-owned dirs, opkg metadata, cache; it does not remove packages in v1. If
the DB is corrupt beyond safe repair, stop, preserve files, diagnostics/CLI.
Remove Entware lists manager-owned paths, package count, freeable space; keeps
`data/` and backups by default; requires re-auth + typed `REMOVE ENTWARE`;
stops services and removes manager-owned firewall/DNS; refuses if ownership
can't be proven; never claims to delete every file. Change storage copies
verified releases/data/backups to a new ext4 disk, verifies hashes, stops,
switches, restarts; it does not copy shared opkg packages or external packages,
so an adopted installation may be incomplete on the new disk. It is a job with
rollback; on failure keep old storage and report the step.
**External USB Application change-storage.** USB Application's change-storage
can repoint `/opt` and create a new empty ASUS app folder. Add-ons detects the
storage-identity change, keeps the old data, and requires Add-ons
change-storage/adoption; it does not auto-start from the new empty folder.
**Browser close/resume.** Setup, adoption, repair, removal, and storage changes
are server-side jobs; closing doesn't stop them. The URL carries the job ID; on
return the wizard opens Job detail. If the manager restarted, the job becomes
`interrupted`; the wizard doesn't claim success and recovery offers retry/repair
after checking the partial install. A storage scan is not a job; reopening scans
again.
**amtm/opkg concurrency.** Before setup, adoption, repair, raw install, or update:
"Don't run amtm or opkg while this operation is in progress." If opkg is busy,
return `E_BUSY` and show what is running if known. Do not force-unlock or kill
opkg. The manager lock is best-effort against tools that don't honor it.
## 8. Job semantics
| State | Meaning | UI | Terminal | Actions |
|---|---|---|---|---|
| `queued` | Waiting for active job | "Queued — position N" | No | Cancel queued |
| `running` | Step executing | Step list + progress | No | Cancel only at safe point; View |
| `cancelling` | Cancel requested | "Cancel requested" | No | View; no second Cancel |
| `succeeded` | Committed and health check passed | Installed / Updated | Yes | Open, View log |
| `failed` | Forward operation failed | "Failed — rolling back" while rollback runs | No until resolved | View log, diagnostics |
| `rolled_back` | Previous state restored | "Rolled back" | Yes | Retry, View log |
| `rollback_failed` | Automatic recovery failed | Red recovery panel | Yes | Recovery, diagnostics; no retry |
| `interrupted` | Manager/power loss before commit | "Interrupted" | Yes | Review, retry after inspection |
| `cancelled` | Stopped before changes | "Cancelled" | Yes | Start again |

`failed` is not terminal while rollback runs. Do not show Retry until it resolves
to `rolled_back`, `interrupted`, or `rollback_failed`; Retry during rollback
competes with recovery.
**Cancellation.** A request, not an immediate action; stop at the next checkpoint.

| Job | Safe | Not safe |
|---|---|---|
| Curated install/update | Queued, resolving, downloading, verifying, preflight | Snapshot, apply, configure, start, health check, rollback |
| Curated remove | Queued, preflight | Stop/remove/config/cleanup once files change |
| Raw package | Queued, downloading, preflight | Once opkg starts applying maintainer scripts |
| Entware bootstrap | Queued, download/verify | Once writing `/opt` starts |

When unavailable: "Cancel is only available before changes start." No general
"Cancel safely". After a safe cancel, verify state before offering "Start again".
**Progress/persistence.** Every job has a stable ID, idempotency key, journal,
and sanitized log. Steps are authoritative; percentage is supplementary. Unknown
totals use an indeterminate bar. The browser never owns job state; local storage
only remembers the last viewed job. Log tail is limited (e.g. 50 lines),
sanitized, and doesn't auto-scroll after the user scrolls up; offer Follow.
History retains 90 days or 100 jobs, whichever comes first; old deep links show
"This job has expired." Activity shows the requester and source IP only to
admins; the support bundle excludes client IPs and session identifiers.
**Manager down.** After three failed polls or explicit `manager=unavailable`:
"Status unknown", keep last step/timestamp, disable actions. Never mark
failed/cancelled/succeeded locally. If the manager returns and the job ID is
active, resume. If gone but the journal wasn't committed, mark interrupted only
when the manager reports it. A crash loop means the WebUI can't inspect the job:
show CLI and diagnostics.
**Failure/retry/rollback.** On `failed`: failed step, summary, error code under
**Details**, Copy diagnostics. Rollback success: "Rolled back. Add-on files and
declared configuration are restored. Shared dependencies and hook side effects
outside those paths may remain." Retry gets a new job ID. Rollback failure: "Automatic
rollback didn't finish. Don't retry. Export diagnostics and follow the recovery
steps." No Retry. Interrupted: "The router restarted before this job finished.
Review the add-on before starting it again." Retry only after the manager
confirms state. Raw failure: "The package may be partially installed. Review it
before trying again." Never show "Rolled back" for raw.
**Queue/multiple admins.** One active job plus a bounded queue. `E_BUSY` means
the queue is full. Show position; allow queued cancellation. Activity records
requester; cancelling another admin's running job names them in the confirmation.
A stale tab must refresh before mutating.

## 9. External package handling
External packages were installed by amtm, the CLI, Diversion, or an older tool.
Groups: **Add-ons** (trust badge; Open/Start/Stop/Update/Remove), **Managed
dependencies** ("Dependency"; view, remove only with reverse-dependency check),
**External packages** ("External · locked" + lock; Details only), **Entware
core** (Details, Repair), and **manager-installed raw packages** ("Unverified
Entware package"; per-package Update/Remove; no auto-update). The external badge
is ownership, not trust.
**External startup is not supervised.** ASUS ipkg apps use
`app_init_run.sh`; adopted Entware packages may install `/opt/etc/init.d/S*`
scripts that `rc.unslung` or user startup scripts start as root. Add-ons does
not verify, pause, revoke, or manifest those scripts in v1. The UI labels them
**External · not supervised**, and Pause all does not claim to stop them.
Curated services are manager-supervised and do not use that directory.
**Locked by default.** Update/Remove/Auto-start disabled; excluded from Update
all, auto-update, and dependency cleanup; files never deleted when removing a
managed add-on; row explains "Installed outside Add-ons. Enable advanced mode to
manage it." If manager state is lost, all packages become external/unknown;
never assume safe to delete.
**Advanced manage flow.** 1) Explain no install record, file manifest, or
rollback. 2) Show name/version, opkg-owned files, reverse dependents, running
service if known, disk use. 3) Warn: "amtm may still manage this package.
Updating or removing it here can conflict with amtm. There is no rollback."
4) Require advanced mode, re-auth, typed `MANAGE`. 5) Record a baseline manifest
and mark **externally managed**; do not reinstall or modify files; it is not
Reviewed by Merlin. 6) Allow individual update/remove, but exclude from
auto-update and Update all; block if another external package depends on it.
7) **Stop managing** returns it to locked without deleting anything. If the
baseline can't be created safely, refuse and show the CLI path.

## 10. Recovery
| Situation | WebUI can | WebUI cannot | Shows |
|---|---|---|---|
| Manager down | Cached state, last job, timestamp, limited bundle if available | Start/stop/install/remove/cancel/repair/re-auth | Manager unavailable, CLI, diagnostics |
| USB offline | Show state, wait, diagnostics | Change files/services on the missing disk | Reconnect, retry |
| Rollback failed | Failed step, logs, bundle, CLI | Auto-repair or "undo" | Red panel, no Retry |
| Interrupted | Show attempt and current object state | Resume mid-step | Review before retry |
| Entware broken | Mount/permission/cache repair, re-check | Reinstall/delete packages silently | Repair, diagnostics |
| JFFS full | Show space, clean logs/backups within policy | Install/update; reset packages | Free-space guidance |
| State corrupt | Preserve, export, reset manager state only | Recover unreadable state/packages | Advanced recovery, CLI |
| Download Master | Explain, open USB Application, rescan | Delete Download Master | Conflict screen |
| Clock unsync | Explain, show NTP | Force a false time | Block installs |
| Critical revocation | Stop, update/remove, show reason | Keep running as if safe | Revocation alert |

**Recovery center rules.** Group by root cause, not code. Each card: what
happened, what changed, what to do. Primary is the safest effective action;
destructive actions live under **Advanced recovery** and are never preselected.
Reset manager state needs re-auth + typed `RESET`; it stops managed services,
removes or reports manager-owned firewall/DNS rules, doesn't delete
packages/data, may lose history, and may require adoption. When manager-down or
rollback-failed, state plainly that SSH may be required and give exact commands
from the support runbook, not invented ones.
**Safe mode.** Stops managed services and removes manager-owned firewall/DNS
rules; preserves files, data, and autostart preferences; does not stop external
services the manager doesn't own. It persists across reboot until the admin
resumes, so a failed add-on cannot restart on the next boot. Entering is
confirmed; leaving starts in dependency order and reports failures
individually.
**Support bundle.** Authenticated, local, allowlist-redacted. Contains versions,
state schema, catalog serial, sanitized logs, manifests, redacted config.
Excludes passwords, Wi-Fi keys, session tokens, private keys, arbitrary files.
Show contents/size before download. A manager-down limited bundle is clearly
labelled.

## 11. Accessibility
**Target:** WCAG 2.2 AA for all tabs/subviews, until an audit with keyboard,
screen reader, zoom, and contrast passes.
**Semantics.** Use `<button type="button">` for actions and `<a href>` for
navigation; never `onclick` on a div/span. Page tabs are real links, not ARIA
tabs, because each is a full page load: `<nav aria-label="Add-ons sections">`
and `aria-current="page"`. In-page tabs (Overview/Configuration/Logs) use
`role="tablist"`, `role="tab"`, `role="tabpanel"`, `aria-selected`,
`aria-controls`, and Left/Right/Home/End. Forms use labels, fieldsets/legends for
permission groups, and `aria-describedby` for help/errors. Tables use `<caption>`,
`<th scope>`, and `aria-sort`. Status is icon + text, never color alone.
Decorative icons are `aria-hidden`; meaningful icons have accessible names.
**Focus.** Skip link to `#addons-main`. Opening a subview focuses its `<h1>`
(tabindex="-1") or error summary; closing returns to the invoker. Modals trap
focus, close on Escape, restore focus, and make background inert. Validation
focuses the error summary (links to fields), not the first field automatically.
Polling never steals focus or re-renders the focused control. After a row action,
keep focus and announce the result.
**Live regions.** Job pill `role="status"` polite, announcing state changes and
terminal results, not every tick. Security/revocation and rollback failure
`role="alert"` once, not per poll. Form success is a polite status. A hidden
summary announces a status change at most every 10 seconds.
**Touch/layout/zoom.** Targets ≥44×44 px with ≥8 px separation. Reflow at 320
CSS px and 200% zoom without loss or horizontal scrolling, except labelled
two-dimensional data tables. No hover-only menus. Text-spacing overrides must
not clip. Respect `prefers-reduced-motion`. Tab labels may wrap but not clip; if
the strip overflows at 1024 px, allow horizontal scroll with visible focus and a
scroll affordance.
**Tables/cards under 768 px.** Semantic table wide; cards narrow with heading
and labelled values. Prefer one DOM with CSS that preserves table semantics; if
flattening loses semantics in testing, render a list instead of a broken table.
Cards keep the same action order/names. Don't hide columns needed for a decision
(version, status, update, lock state). Test text 4.5:1, large text/UI 3:1, focus
3:1; default and ROG themes, high contrast, 200% zoom, keyboard only, one screen
reader, long translations; badges/warnings must survive greyscale.

## 12. Localization
**Pipeline.** Add keys and translations to `release/src/router/www/EN.dict`
and the locale `*.dict` files; `www/Makefile` runs `LnxDictPrep` or
`gendict.pl` to generate installed dictionaries. Never hand-edit only the
output. `dictctrl.txt` is the model-to-supported-language list and
`HdrMapping.txt` maps language codes to display names; update those only when
adding a model or language, not for individual strings. The tree has 26
`*.dict` files: 25 locale dictionaries (`BR, CN, CZ, DA, DE, EN, ES, FI, FR,
HU, IT, JP, KR, MS, NL, NO, PL, RO, RU, SL, SV, TH, TR, TW, UK`) plus generated
`temp.dict`. `EN.dict` is the source/reference; keep key parity. Use an
`Addons_` prefix; one key per sentence/short label; never concatenate
translated fragments. Preserve `%@` placeholders exactly; missing/extra fails
the check. No
HTML in catalog content; UI chrome may use existing dictionary markup, but
Add-ons should prefer plain text/native elements. Complex plural languages need
plural keys, not "1 item(s)".
**Catalog fallback.** Resolution: exact UI locale → base language → `en`.
Fallback is silent for layout but honest for the reader: if English is shown
while the UI isn't English, add a small "English" tag and `lang="en"` on that
text. No runtime machine translation. If a field is missing everywhere, show the
add-on ID under **Details**, not as the primary title.
**Permission translations.** `addons_perm_<id>` + `addons_perm_<id>_desc` per known ID; never use
a raw ID as the primary label. Unknown IDs show "Unknown permission" plus the ID
under **Details**, high-risk styling, never hidden. Firewall/DNS rule types,
directions, and scopes also use keys; don't build sentences from enum names.
**Formatting.** Dates/times use router local time zone and locale; keep ISO in
`datetime` and **Details**. Relative times are allowed for recent events but
need an absolute timestamp in title/details. Sizes use IEC units with bytes in
**Details** and locale decimal separators. Versions, hashes, and package names
are LTR; wrap in `<bdi>`. Use `Intl.PluralRules` where available with
`one/few/many/other` keys, fallback `other`; never ship "1 update(s)". Use the
same number formatter everywhere; no string-concatenated numbers.
**Long strings/layout.** Assume 30% expansion. Buttons grow/wrap; don't truncate
the verb. Cells wrap; names truncate with an accessible full name, not only a
title attribute. No essential text in images. Tab labels are tightest: test all
25 locales at 1024 px and 200% zoom; scroll rather than clip. Warning copy is
never abbreviated to fit.
**QA.** CI checks key parity with `EN.dict`, placeholder parity, duplicates,
empty values, untranslated `Addons_` and `addons_perm_` keys. Pseudo-locale
with 30% expansion.
Native review for security warnings, consent, and destructive actions; a
mistranslated warning is a product defect. Keep a glossary for add-on, Entware
package, external package, reviewed, signed, unverified, revoke, roll back.

## 13. Copy deck
### 13.1 Terminology
Use **add-on** (not app/plugin), **Entware package** (not add-on), **external package** (not unmanaged/orphan), **Reviewed by Merlin** (not verified/official), **Signed** (not reviewed), **Unverified Entware package** (not unsafe), **needs review** (not incompatible), **revoked** (not blocked), **rolled back** (not undone), **storage disconnected** (not offline), **manager unavailable** (not daemon down), **cancel requested** (not cancelled). Keep the same nouns everywhere: add-on, package, dependency, job, storage.
### 13.2 Trust badges
| Badge | Visual | Meaning | Never say |
|---|---|---|---|
| **Reviewed by Merlin** | Filled check shield | Source, build, permissions, hooks, removal reviewed. Official catalog. | "Guaranteed safe", "no bugs", "audited by ASUS" |
| **Signed** | Outlined key/signature | Future community tier: metadata/artifacts signed and hash-pinned; publisher identity attested. Hidden in v1. | "Reviewed", "verified by Merlin" |
| **Unverified Entware package** | Dashed outline + warning triangle | Upstream; transport/hashes may be checked; content not attested. | "Safe", "verified", "Merlin approved" |

Always icon + text, never icon alone. A review badge appears only after signature and hash verification. If metadata claims a badge but verification fails, show no badge and block install. Link to "What these badges mean." **External · locked** is ownership, not trust.
### 13.3 Status copy
| Status | Explanation | Next action |
|---|---|---|
| Entware ready | Storage and package manager available. | Browse add-ons |
| Entware not set up | Add-ons needs Entware on USB storage. | Set up Entware |
| Download Master conflict | Download Master is using `/opt`. | Remove it in USB Application |
| USB storage disconnected | The drive that holds Entware isn't connected. | Reconnect and retry |
| USB storage is full | Not enough space to change add-ons. | Free space |
| Manager unavailable | The add-on manager isn't responding. | Open Recovery |
| Catalog is out of date | The last signed catalog is old. | Refresh catalog |
| Catalog can't be verified | Signature or expiry check failed. | Retry or diagnostics |
| You're offline | The router can't reach the internet. | Cached content remains |
| Update available | A newer curated version exists. | Review update |
| Needs review | Firmware changed; the add-on is stopped. | Review add-on |
| Revoked | This version is no longer trusted. | Update or remove |
| External · locked | Installed outside Add-ons. | Details; advanced manage |
| Queued | Waiting for the active job. | Cancel if queued |
| Cancel requested | Waiting for a safe stopping point. | Wait |
| Rolled back | Add-on files and declared config restored; shared dependencies and hook side effects may remain. | Retry or View log |
| Rollback failed | Automatic recovery didn't finish. | Recovery / diagnostics |
| Interrupted | Router restarted before the job finished. | Review before retry |

Running/Stopped/Starting/Failed/Succeeded/Cancelled use the plain service/job labels; "Failed job" means the operation didn't finish, next action View job/Recovery. "Cancelled" means stopped before changes; next action Start again.
### 13.4 Error copy
Friendly title in primary UI; code, job ID, and technical detail under **Details** or in the bundle. Never make `E_SIGNATURE` the headline.

| Code / title | Next action | Code / title | Next action |
|---|---|---|---|
| `E_INVALID` That request wasn't valid | Reload | `E_NOT_FOUND` We couldn't find that item | Refresh |
| `E_AUTH` Your session expired | Sign in | `E_CSRF` Security check failed | Reload |
| `E_RATE_LIMIT` Too many attempts | Wait | `E_TIMEOUT` The router took too long | Retry |
| `E_BUSY` Another operation is running | Activity | `E_UNSUPPORTED` Not supported on this router | Details |
| `E_INCOMPATIBLE` Not compatible with this firmware | Requirements | `E_NO_ENTWARE` Entware isn't set up | Set up |
| `E_STORAGE` There's a storage problem | Check USB | `E_STORAGE_OFFLINE` USB storage disconnected | Reconnect |
| `E_JFFS` Router storage unavailable/full | Free space | `E_DISK_FULL` Not enough disk space | Free space |
| `E_CLOCK` Router clock isn't set | Sync time | `E_IO` Couldn't read or write a file | Retry/diagnostics |
| `E_KEY` Signing-key problem | Refresh/support | `E_STATE_CORRUPT` Add-on state is damaged | Recovery |
| `E_SIGNATURE` Catalog couldn't be verified | Refresh/diagnostics | `E_HASH` Download damaged or altered | Retry |
| `E_INDEX_EXPIRED` Catalog is out of date | Check updates | `E_INDEX_ROLLBACK` Catalog older than installed | Refresh |
| `E_REVOKED` This version was revoked | Security notice | `E_DEPENDENCY` Dependency missing/conflicts | Details |
| `E_CONFLICT` Another package conflicts | Details | `E_PERMISSION` Permission or WAN setting missing | Review |
| `E_DNS_APPLY` DNS change failed validation | Retry/diagnostics | `E_SERVICE_FAILED` Service didn't start | View logs |
| `E_ROLLBACK_FAILED` Recovery didn't finish | Recovery; don't retry | `E_INTERRUPTED` Job was interrupted | Review |
### 13.5 Buttons, warnings, microcopy
Buttons: Install, Update, Remove and keep data, Remove and delete data, Pause all add-ons, Resume all, Open recovery, Retry, Cancel, Download support bundle, Open <name> interface. Never use OK/Submit/Yes/Continue for a destructive decision; "Continue" is only for a non-destructive wizard step.

**Raw package:** "This package is not reviewed by Merlin. Its install scripts run as root and can change anything on the router. There is no rollback. Only continue if you trust the package source."

**External manage:** "amtm or the command line installed this package. Add-ons has no install record or rollback for it. Updating or removing it here may conflict with amtm. Type MANAGE to continue."

**WAN:** "This add-on can be reached from the internet. Anyone who finds the port can attempt to connect. Only continue if you understand the risk."

**Root:** "This add-on's installer or service runs as root. A flaw in it could compromise the router. This is allowed only for reviewed catalog add-ons."

**Delete data:** "This deletes the add-on's data and backups. It can't be undone. Type DELETE to confirm."

**Manager down:** "The add-on manager isn't responding. Installed add-ons may still be running. You can view the last known state and export diagnostics, but you can't start, stop, install, or remove anything from this page."

Lead with consequence, then cause, then action. Use "couldn't"/"didn't" for failures; don't blame the user. No developer codes in headlines, toasts, or buttons. Don't say Success for queued/running; don't say Verified for signed-only or raw; don't say Removed until confirmed; don't use Safe/Secure as a blanket adjective. Sentence case for buttons, headings, labels.

## 14. Wireframes
Layout/state references, not pixel specs; strings are examples.
### 14.1 Updates
```text
Add-ons / Updates
[ Discover ] [ Installed ] [ Updates ] [ Activity ] [ Settings ]
Entware ready · 38.4 GB free       Catalog current · 10:32       2 updates
Updates                                      Auto-update: Security only
Security updates (1)
[shield] Transmission 4.0.6 → 4.0.7  Security  Reviewed by Merlin  3.1 MB
         Fixes CVE-2026-XXXX · Restart required      [Changelog] [Update]
Add-on updates (1)
Syncthing 1.27.9 → 1.28.0  42 MB  Reviewed by Merlin  Minor update
         No new permissions                         [Changelog] [Update]
Not included: 4 external packages and 12 raw Entware packages. [Why?]
[Update all eligible (2)]                         [Check for updates]
```
### 14.2 Activity
```text
Add-ons / Activity
Active job
Installing Transmission 4.0.6                    Running  02:14
[x] Verify catalog  [x] Download  [x] Verify  [>] Apply (6/10)
[==============--------------------------]          [View job] [Cancel]
Queue (1)
  #1  Update Syncthing 1.28.0   queued by admin    [Cancel]
History
  Time          Operation   Add-on          Result       Duration  User
  10:24 04 Dec  Install     Transmission    Succeeded    00:48     admin
  09:58 04 Dec  Update      Entware core    Failed       01:12     admin
                                                  [Download log]
```
### 14.3 Settings
```text
Add-ons / Settings
Updates
  Channel            ( ) Stable  ( ) Beta
  Check for updates  [ Manual v ]   Last checked: 10:32
  Auto-update        ( ) Off  (•) Security only  ( ) All curated
  [Save update settings]
Advanced mode                                 Off
  Raw Entware packages are hidden.           [Enable advanced mode]
Network exposure                              Off
  WAN rules are disabled.                    [Enable WAN exposure]
Entware
  Status: Ready · /dev/sda1 · ext4 · 38.4 GB free
  [Repair] [Change storage] [Remove Entware]
Startup and safe mode                         Off
  [Pause all add-ons]
Catalog
  Source: Merlin official · Stable · Serial 1042
  Key fingerprint: ABCD 1234 ...                             [Details]
Diagnostics
  [Download support bundle]  [Copy summary]
```
### 14.4 Install consent with permission delta
```text
Install Transmission 4.0.6
Reviewed by Merlin · Media · GPL-2.0-or-later · 3.1 MB
What will happen
  1. Download and verify the signed add-on.
  2. Install in the Add-ons release directory (for example
     `/opt/addons/releases/merlin.transmission/4.0.6`).
  3. Start the service and check port 9091.
  4. Keep existing data in the Add-ons data directory (for example
     `/opt/addons/data/merlin.transmission/`).
Permissions
  [elevated] Run a background service — dedicated user, not root.
  [elevated] Open a LAN port — TCP 9091, LAN only.
  [high]     Change firewall rules — one manager-owned rule. [Why?]
This version adds:
  + Open a LAN port (TCP 9091)                        [Review]
  - Read access to /tmp                                [Details]
  Unchanged: 3 permissions
Dependencies: libevent 2.1.12-1 (private bundle) · 1.2 MB
[ ] I understand this add-on runs third-party code with these permissions.
Password (re-authentication required)  [____________________]
[Cancel]                                             [Install]
```
### 14.5 Entware setup
```text
Set up Entware · Step 1 of 4: Storage
Connect a USB drive formatted as ext4.
(•) USB Drive 1   /dev/sda1   /tmp/mnt/sda1   57.3 GB   ext4   38.4 GB free
( ) USB Drive 2   /dev/sdb1   /tmp/mnt/sdb1    1.8 TB   exFAT   1.6 TB free
    Not eligible: Entware requires ext4.
[ ] I understand Entware will be installed on this drive. Back up important
    files first.
[Cancel]                                      [Continue]
```
### 14.6 Recovery center
```text
Add-ons / Recovery
Manager unavailable                                    Cached 10:28
What happened
  The add-on manager stopped responding during Update Syncthing.
What changed
  The job didn't commit. The add-on may still be running.
What you can do
  Wait for the manager to restart, then reload. If it keeps failing, export
  diagnostics. Starting, stopping, and retrying are unavailable here.
[Retry connection] [Download limited bundle] [Copy CLI instructions]
Details: manager timeout · job job_01J...
```
### 14.7 Raw package browse and consent
```text
Add-ons / Entware packages
[!] Unverified Entware packages. Not reviewed by Merlin. No rollback.
Search packages…                                      [Refresh package list]
Package              Version      Size      Status
transmission-daemon  4.0.6-1      1.8 MB    Not installed       [Details]
nano                 8.2-1        420 KB    External · locked   [Details]
transmission-daemon 4.0.6-1
Unverified Entware package · 1.8 MB · Entware feed
[!] Its install scripts run as root. There is no rollback. The router
    does not manage its service.
[Cancel]                                      [Install unverified package]
```

## 15. Open questions

Only two questions remain open; the rest are decided below and must not be
reopened during implementation without a design change.

1. **External manage.** Phase 0 must confirm the backend can create a baseline
   manifest without reinstalling the package. If it cannot, v1 external
   packages are read-only and the UI links to amtm/opkg.
2. **Catalog translations.** Confirm the owner for catalog translation quality
   and whether the "English" tag is per field or per card. English fallback is
   mandatory either way.

Decided defaults:

- 1 GiB minimum free space; warn below 2 GiB; new setup ext4-only; existing
  ext3 adoption allowed.
- Five-minute re-auth window; raw installs and external manage always require
  fresh confirmation.
- ASCII typed phrases (`ALLOW`, `RAW`, `MANAGE`, `DELETE`, `RESET`).
- "Update all" excludes raw, external, major/breaking, manual-only, and
  permission-changing updates.
- History: 90 days or 100 jobs, whichever first.
- Any admin may cancel with confirmation and audit.
- No live counts in the static menu tree.
- Raw packages use a separate Entware view, not Discover.
- UI4/wrapper is a follow-up with a full-page fallback if needed.
- Remove Entware keeps the manager `data/` directory and backups by default.
- Diagnostics bundle: 10 MiB or 60 seconds.
- v1 hides the **Signed** badge; only Reviewed and Unverified are shown.
- Icons: schema limits (64 KiB, 16-512 px); category fallback.
- Curated services are manager-supervised and stay out of
  `/opt/etc/init.d`; ASUS ipkg apps keep `app_init_run.sh`, adopted Entware
  services keep `rc.unslung`/user startup scripts, and both are labelled
  **External · not supervised** where applicable. Pause all does not stop
  them.
- v1 DNS is private-zone-only; public/delegated domains are a follow-up.
- `dns.record` consent binds name, type, value, and TTL.

## 16. Review checklist
- [ ] Every screen has default/loading/empty/offline/action-required states, a disabled reason, and a next action.
- [ ] No screen claims rollback for raw packages or shared opkg dependencies; destructive actions have typed confirmation or a safe alternative.
- [ ] WAN/root actions have re-auth, persistent warning, and a consent record; deep links never auto-submit or trust query parameters.
- [ ] Five ASP paths exist in both v1 menu trees and exclusion logic; TUF/BUSINESS/UI4/GS are absent and listed as follow-ups.
- [ ] The storage/ownership gate runs before `.asusrouter`; curated services start only after manifest verification; ASUS ipkg apps and adopted Entware `rc.unslung` services still start.
- [ ] Pause all copy says external/legacy services may keep running and does not claim to supervise them.
- [ ] Manager-down and rollback-failed copy matches the capability matrix; no developer codes in primary UI.
- [ ] Dictionary keys and permission translations have owners.
- [ ] Keyboard, screen reader, 200% zoom, 44 px targets, and table-to-card have named test cases.
- [ ] Both open questions are resolved or explicitly deferred in the phase-0
      plan before implementation starts.

## 17. References
- [Phase 0 execution plan](phase-0-plan.md)
- [Secure Software Center design](secure-software-center.md)
- [Catalog and permission schema](catalog-schema.md)
- [Architecture overview](../ARCHITECTURE.md)
- [Router component catalog](../router-components.md)
- [RC service catalog](../rc-services.md)
- [Software Center architecture diagram](../diagrams/addons/software-center-architecture.mmd)
- [Install transaction diagram](../diagrams/addons/install-transaction.mmd)
- [USB start gate diagram](../diagrams/addons/usb-start-gate.mmd)
