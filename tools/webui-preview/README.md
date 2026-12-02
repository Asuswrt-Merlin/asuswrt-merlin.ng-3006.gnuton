# Web UI local preview

Serve the real `release/src/router/www` files in a desktop browser with mock
router state, without building firmware or flashing a device.

The router's `httpd` evaluates `<% ... %>` expressions and replaces
`<#Dictionary#>` keys at request time. This tool does the same on the fly, so
CSS, JavaScript and page markup changes show up on the next page load. It is
aimed at visual work (including the Legacy/Modern theme) and page-level smoke
tests, not at emulating router behaviour.

## Quick start

```sh
python3 tools/webui-preview/preview.py
```

Open <http://127.0.0.1:8099/__preview/>.

```sh
# Start on a specific build/appearance
python3 tools/webui-preview/preview.py --profile gt-be98-rog --theme modern

# List the available profiles
python3 tools/webui-preview/preview.py --list-profiles

# Render every page/script and check the served JavaScript syntax
python3 tools/webui-preview/preview.py --audit

# Capture real pages with headless Chrome
python3 tools/webui-preview/preview.py --shot /index.asp /Advanced_System_Content.asp
```

Only Python 3.8+ is required. `node` is used by `--audit`, and Chrome/Chromium
by `--shot`; both are optional.

## Profiles

The profiles mirror the builds in `.github/workflows/github-actions.yml` and the
overlays applied by `release/src/router/www/Makefile`:

| Profile | Model | UI |
|---|---|---|
| `gt-be98` | GT-BE98 | default |
| `gt-be98-rog` | GT-BE98 | ROG |
| `rt-be58u` | RT-BE58U | default |
| `rt-be82u` | RT-BE82U | default (default profile) |
| `rt-be82m` | RT-BE82M | default |

The ROG/TUF/TS/UI4/business/proart builds intentionally do not offer the
Legacy/Modern setting. Selecting Modern on `gt-be98-rog` should leave the UI in
its branded legacy look; that is a useful check in itself.

Select a profile in the control page, or pass `--profile`. The selection is
stored in the `preview_profile` cookie, so normal menu and tab navigation keeps
the same simulated device.

### Adding a model or UI variant

Add an entry to `profiles.json`:

```json
"rt-be99u": {
  "label": "RT-BE99U (default UI)",
  "model": "RT-BE99U",
  "ui": "default",
  "menuTree": "menuTree.js",
  "bands": ["2g1", "5g1", "6g1"],
  "overlays": [
    "sysdep/FUNCTION/QIS_V3",
    "sysdep/RT-BE99U/www",
    {"path": "images/new", "map": "images"},
    "sysdep/FUNCTION/SITE_SURVEY",
    "sysdep/FUNCTION/VPNC_V2",
    "sysdep/FUNCTION/VPNS_V2",
    "sysdep/FUNCTION/SDN",
    "sysdep/FUNCTION/RWD_UI"
  ],
  "nvram": {"productid": "RT-BE99U", "odmpid": ""},
  "features": {"6G": 1, "triband": 1}
}
```

Overlay entries are applied in build order, so later entries win. An object
entry with `path` and `map` behaves like the build's `cp images/new/. images/`
a file under the overlay is served under the `map` prefix. The `bands` list
generates `wl*_nband`, `wl*_ssid`, `wl_ifnames` and `wlnband_list`. `features`
is merged into the `get_ui_support()` object read by `isSupport()`.

## Control page and cookies

`/__preview/` has the device/appearance selectors, common pages and a filtered
list of every page. The selections are stored in cookies:

* `preview_profile` - profile id from `profiles.json`
* `preview_theme` - `legacy` or `modern`

They can also be set with a redirect, which is handy in scripts:

```text
/__preview/config?profile=rt-be82u&theme=modern&next=/Advanced_System_Content.asp
```

Every HTML page gets a small floating badge injected before `</body>` with the
current profile and theme. Its `reload` checkbox controls automatic refresh
when a source file changes. Add `?__preview_bare=1` to a page URL to hide the
badge, or start with `--no-toolbar`.

## What is mocked

* `nvram_get`, `nvram_match`, `nvram_char_to_ascii`, `get_ui_support`,
  `wl_nband_info`, `get_parameter` and the other common ASP functions, with the
  same escaping rules as `release/src/router/httpd/web.c`.
* `EN.dict` lookups (`<#...#>`) and the `ZVMODELVZ` model substitution normally
  done by `gendict.pl`.
* `/appGet.cgi` hooks (nvram reads, UI support, client list/wifi placeholders)
  and the apply/login endpoints.

Everything else is intentionally shallow. Unknown ASP functions render as an
empty string and are listed by `--verbose` and `--audit`; the form apply path
does not write anything.

## Audit and screenshots

`--audit` renders every page and JavaScript file through the same ASP/dictionary
pipeline used by the server, then runs `node --check` on the scripts. It reports
the ASP functions and dictionary keys that are not mocked. The upstream
`dashboard/`, `mobile/` trees and the vendor minified libraries are excluded
from the page list; `dashboard/js/basic.js` is already syntactically incomplete
in the source tree.

`--shot /page.asp [more pages]` starts a temporary server, captures each page
with headless Chrome into `tools/webui-preview/.artifacts/`, and exits. Use
`--out DIR`, `--window-size WIDTH,HEIGHT`, `--profile` and `--theme` to control
the capture. The output files are ignored by git.

## Limitations

* Mock data only: no live clients, traffic counters, USB disks, certificates
  or VPN state.
* Pages for features that are disabled on the selected build may be absent;
  the preview does not run the Makefile's removal rules.
* Broken symlinks in a `sysdep/<MODEL>/www` overlay are skipped, matching the
  build's `cp -rfL ... || true` behaviour.
* The classic web UI is targeted; the new `dashboard/` and mobile UI trees are
  not part of the page list.
* Do not expose the server on an untrusted network. It only listens on
  `127.0.0.1` by default and serves the repository's web tree.

## Relationship to the checks

`tests/webui-theme/run.sh` remains the automated gate (static contracts, a
`node:vm` gating matrix and a headless-Chrome smoke test with fixtures). This
tool complements it by rendering the actual pages while you edit them.
