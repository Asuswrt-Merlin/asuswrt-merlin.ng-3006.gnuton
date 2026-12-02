# Web UI theme checks

Dependency-free checks for the Legacy/Modern Web UI theme (`webui_theme_mode`,
issue #49). They verify the nvram write gate, the System page row, the
`state.js` runtime, the scoped CSS layer, the dictionary pipeline, the docs and
the cross-file contract. The `visual` check additionally needs `google-chrome`
or `chromium`; without one it prints `SKIP` and passes. The opt-in `preview`
check renders the real pages in Chrome and is not part of the default run. No
npm, pip or network access is needed: only `bash`, `python3`, `node` (22+),
`perl` and optionally Chrome.

## Run

```sh
bash tests/webui-theme/run.sh                 # the six default checks
bash tests/webui-theme/run.sh --only matrix   # one check
bash tests/webui-theme/run.sh --only css,tokens
bash tests/webui-theme/run.sh --only asp --only dict
bash tests/webui-theme/run.sh --only preview  # opt-in real-page check
```

`--only` accepts a comma-separated list and may be repeated. Unknown names
exit with status 2. Every check runs even after a failure; the script prints
`PASS <name>: ...` / `FAIL <name>: ...` / `SKIP <name>: ...` and a summary, and
exits 1 if anything failed. The summary counts user-facing names, not the
individual sub-checks a group expands to.

`dict` runs both dictionary checks. `static` runs every static check,
including `dict-static` (but not the slower `dict-pipeline`).

## Checks

| Name | What it covers |
|---|---|
| `static` | All static checks below (including `dict-static`) |
| `nvram` | `defaults.c` has `webui_theme_mode=legacy` with `CKN_STR8`+ |
| `asp` | `Advanced_System_Content.asp` row is hidden, has both options via `nvram_match`, and `initial()` calls `init_webui_theme_mode()` which reads `webuiTheme.supported` |
| `state` | `state.js` markers, `_webuiThemeRequestedModern` prelude using `nvram_match("webui_theme_mode", "modern", "1")` wrapped in `String()` (never `nvram_get`, whose raw value can contain a backslash), block at top level (brace depth 0) after the `var isKimetsu` / `var isEva` anchors, injected CSS paths exist, no `?v=` |
| `css` | `css/webui-modern/*.css`: braces, `@media`/`@supports` only, every selector scoped to `html[data-webui-theme="modern"]`, forbidden constructs, local `url()` targets, < 60 KiB, `!important` audit |
| `tokens` | Every `var(--x)` is defined in the modern CSS or `css/color-table.css`, or has a fallback; no ROG-only fonts. Prints `SKIP` while no modern CSS exists |
| `icons` | `images/webui-modern/icons/*.svg`: at least 14 SVGs, valid XML, `viewBox="0 0 24 24"`, `currentColor`, each < 4 KiB, no scripts/external refs/`url()`. Every `.menu_*`/`css/icon.css` class that paints a background image must be covered by `webui-modern-icons.css` or listed in the `webui-icon-exempt:` vendor-logo comment; icon mask `url()` targets must resolve and sprite backgrounds are rejected |
| `dict` | `dict-static` + `dict-pipeline` |
| `dict-static` | All 25 `*.dict` files define the three theme keys with non-space values plus `Configuration_theme`, no duplicates or commented-out matches |
| `dict-pipeline` | Real `LnxDictPrep` run for `RT-BE82U` (25 dicts, new keys in `EN.dict`) plus a `gendict.pl` smoke test |
| `matrix` | `node:vm` matrix of `state.js`: supported/branded, legacy/modern/invalid requests, boolean `requested`, link order, `document.write` vs `head.appendChild`, no `?v=`; plus the `Main_Login.asp` gate across 14 requested/branded/CoBrand/GD/webWrapper cases with 4 mutation self-tests |
| `contract` | Assets injected by `state.js` resolve, ASP and `EN.dict` agree on the three keys |
| `docs` | `docs/webui-theme-mode.md` exists, has the Security, Rollback, gating and coverage sections, and mentions `webui_theme_mode`, `nvram commit`, `ROG`, `TUF`, `TS_UI`, `UI4`, `business`, `proart`, `webWrapper`, `CoBrand`, `String(<%`, `No remote`, `Admin-only` and `color-table.css`; `README-merlin.txt` mentions `Web interface:`, `Legacy/Modern`, `Administration - System` and the non-branded wording |
| `visual` | Headless-Chrome smoke test: serves a minimal docroot (`shell.html`, `www`, `images`, `fonts`) on 127.0.0.1, renders the fixture with and without modern CSS, asserts the legacy textures are replaced, modern text stays readable (>= 4.5:1), Roboto actually loads via `document.fonts.check()`, the body font includes Roboto, `.input_option` is rounded, the menu/status icons switch from sprite backgrounds to text-coloured masks and still have a rendered box, the closed `state.js` banner fits its 54px bar with no child overlap or clipping at 1280px and 1024px, the open language menu stays anchored below the bar and paints above the status bar (and legacy keeps `title_bg.png`), logo/button heights stay at 36/40/34px, and nothing overflows at either width. Prints `.artifacts/*.png` screenshots. Prints `SKIP` and exits 0 when Chrome is absent |
| `preview` | Opt-in real-page check via `tools/webui-preview/preview.py --probe` at 1280x900. Modern `rt-be82u`: header shell, APP icon masks, Parental Controls populated + empty, IPv6 status empty/enabled + settings disabled/dhcp6, VPN inactive/configured, System, AiProtection and YandexDNS tables, and the login card. Legacy `rt-be82u`: the same key pages. Branded: `gt-be98-rog` and the TUF/TS_UI/UI4/business/proart/CoBrand/GD login gates. Asserts theme, modern CSS link counts, banner containment/overlap, no overflow, no broken visible images, no uncaught console errors and the per-page selectors. Not part of the default run; prints `SKIP` and exits 0 when Chrome is absent |

`dict-pipeline` uses the prebuilt 32-bit `LnxDictPrep` under
`release/src/router/tools/Lnx_AsusWrtDictPrep/`. It fails rather than skips when the
binary or its 32-bit loader is unavailable, so a static-only CI job should select
`static,matrix,contract,docs` and leave `dict-pipeline`/`visual` to the full local
run. Both are part of the default run (`visual` skips cleanly without Chrome);
`preview` is not in the default run at all and must be selected explicitly with
`bash tests/webui-theme/run.sh --only preview`.

## Real-page preview check and manual probe

`bash tests/webui-theme/run.sh --only preview` is the committed real-page check.
It runs `tools/webui-preview/preview.py --probe` for each scenario; the probe
starts its own temporary preview server and prints one JSON report per page.
`check_preview.py` parses those reports and asserts the real ASP pages, not the
fixtures. The check is opt-in and is deliberately **not** part of the default
run, so the default six checks never need Chrome.

The modern `rt-be82u` pages cover `/index.asp`, `/APP_Installation.asp`,
`/ParentalControl.asp` (populated and empty state), `/Main_IPV6Status_Content.asp`
(empty and enabled), `/Advanced_IPv6_Content.asp` (`disabled` and `dhcp6`),
`/Advanced_VPNStatus.asp` (inactive and configured), `/Advanced_System_Content.asp`,
`/AiProtection_WebProtector.asp`, `/YandexDNS.asp` and `/Main_Login.asp`.
Legacy covers the same key pages, and the branded runs cover `gt-be98-rog` plus
the TUF/TS_UI/UI4/business/proart/CoBrand/GD login gates. Every page must be
free of horizontal overflow, broken visible images and uncaught console errors;
modern `rt-be82u` admin pages must also keep the banner children contained
without overlap. `gt-be98-rog` keeps its branded legacy header (its
absolute-positioned navigation is pre-existing and not part of this phase), and
its login overlay has no `data-webui-theme` attribute, so that page asserts zero
modern links only and allows the preview-only `chdom.json` console error.

`tools/webui-preview/preview.py --probe` is also the manual development loop for
real-page work. Without Chrome the command prints `SKIP probe: ...` and exits 0.

```sh
# Header and APP page, with selector detail
python3 tools/webui-preview/preview.py --profile rt-be82u --theme modern \
  --probe --selector ".banner1" --selector ".app_list" \
  --selector ".app_list::after" /index.asp /APP_Installation.asp

# Parental Controls: populated and empty-state scenarios
python3 tools/webui-preview/preview.py --profile rt-be82u --theme modern \
  --nvram MULTIFILTER_ALL=1 --nvram MULTIFILTER_ENABLE=1 \
  --nvram MULTIFILTER_MAC=AA:BB:CC:DD:EE:01 \
  --nvram MULTIFILTER_DEVICENAME=Test-Laptop \
  --nvram "MULTIFILTER_MACFILTER_DAYTIME_V2=<1>" \
  --probe --selector ".parental_table" \
  --selector ".parental_table > tbody > tr" \
  --selector ".parental_table .edit_btn" \
  --selector ".parental_table .remove_btn" /ParentalControl.asp

python3 tools/webui-preview/preview.py --profile rt-be82u --theme modern \
  --nvram MULTIFILTER_ALL=1 --nvram MULTIFILTER_ENABLE= \
  --nvram MULTIFILTER_MAC= --nvram MULTIFILTER_DEVICENAME= \
  --probe --selector ".parental_table" \
  --selector ".parental_table > tbody > tr" \
  --selector ".parental_table > tbody > tr > td[colspan]" /ParentalControl.asp

# IPv6 rows, VPN status and the branded login gate
python3 tools/webui-preview/preview.py --profile rt-be82u --theme modern \
  --asp 'get_ipv6net_array=var ipv6cfgarray = [["IPv6 Connection Type","Native"],[]]; var ipv6clientarray = [[]];' \
  --sysinfo pid.vpnserver1=1 \
  --probe /Main_IPV6Status_Content.asp /Advanced_VPNStatus.asp
python3 tools/webui-preview/preview.py --profile rt-be82u --theme modern \
  --feature tuf=1 --probe --selector "#login_filed" /Main_Login.asp
```

Check each report for non-empty `errors`, `brokenImages`, `overflow: true`,
`banner.contained: false` or `banner.overlaps`, then inspect the per-selector
fields. The scenario flags `--nvram`, `--asp`, `--sysinfo` and `--feature` are
repeatable; `--nvram` is applied after the theme default so it can override
`webui_theme_mode`. The JSON schema is documented in
`tools/webui-preview/README.md`.

The default `run.sh` does not require Chrome: the `visual` check runs when
Chrome is available and prints `SKIP` when it is not. The real-page `preview`
check is opt-in (`bash tests/webui-theme/run.sh --only preview`), so the default
six checks never depend on Chrome.

## Expected red during the implementation tasks

The harness is written before the feature. Until the corresponding task lands:

- `nvram` is red until T2.
- `asp` and both dictionary checks are red until T3.
- `state`, `matrix` and `contract` are red until T4. `contract` needs the T3
  dictionary keys and the T4 CSS paths, so it goes green at T4.
- `css` is red until the three `css/webui-modern/*.css` stubs exist (T4) and
  the selector/url checks pass (T5-T7).
- `tokens` skips while no modern CSS exists; it is red once modern CSS uses
  variables that are not defined in the modern CSS or `css/color-table.css`
  and have no fallback.
- `docs` is red until T8.
- `visual` passes on the fixture once T5 lands (T6 adds the menu/status icon
  assertions), and is skipped on machines without a headless Chrome. It never
  gates builds on Chrome availability.
- `preview` is the opt-in real-page check; it is green once the close-out
  scenarios land, skips without Chrome, and is not part of the default run.

## Notes

- For interactive work on the real pages (not fixtures), use
  `tools/webui-preview/`. It serves `release/src/router/www` with mock nvram,
  dictionary substitution and device/brand profiles, so CSS and JavaScript can
  be inspected in a desktop browser without building or flashing firmware.
- Each script resolves the repository root from its own location, so it can be
  run from any directory.
- Temporary files are created with `mktemp -d` and removed on exit.
- `LnxDictPrep` needs its output directory to exist; `check_dicts.sh` creates
  it. `gendict.pl` writes a scratch `dict.tmp` in `www/`; the script preserves
  a pre-existing file and removes the one it creates.
- `check_contract.py` resolves `/css/...` paths through `www/` first and then
  through `www/sysdep/FUNCTION/*/` overlays, because per-model overlays are
  copied over `www/` at build time. It implements both `contract` and `docs`.
- The CSS scanner blanks `data:` URL payloads before brace accounting, so an
  inline SVG containing `;` or `}` cannot corrupt the structural checks.
- `window.webuiTheme.requested` must be the boolean `_webuiThemeRequestedModern`
  value (the raw request). `window.webuiTheme.mode` is the effective
  `legacy`/`modern` mode. The matrix rejects strings and normalized modes for
  `requested`.
- The `state` placement guard scans JavaScript brace depth from the top of
  `state.js`, skipping strings, template literals, comments and regex literals.
  Regex detection is a previous-token heuristic; it is correct for `state.js`
  and documented in `check_static.py`.
