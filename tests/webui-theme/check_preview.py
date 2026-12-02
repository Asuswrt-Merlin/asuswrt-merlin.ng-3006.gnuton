#!/usr/bin/env python3
"""Real-page assertions for the Legacy/Modern Web UI theme (issue #49).

Drives ``tools/webui-preview/preview.py --probe`` over the real ASP pages with
mock router state and checks the JSON report for each page.  Chrome is
optional: when it is missing the check prints SKIP and exits 0, matching the
``visual`` check.  Stdlib only; no jq, npm or pip.

The probe starts a temporary preview server per invocation, injects the error
collector and prints one JSON object per page.  Keep the scenarios here in
sync with the pages documented in ``docs/webui-theme-mode.md``.
"""

import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PREVIEW = ROOT / "tools/webui-preview/preview.py"

MODERN = "modern"
LEGACY = "legacy"
ANY_THEME = "any"


def selector(**spec):
    return spec


def page(path, selectors=None, theme=None, modern_links=None, banner=None,
         allow_errors=()):
    """Describe one probed page.

    ``theme=None`` means "use the scenario theme"; ``ANY_THEME`` skips the
    theme-attribute assertion (branded login overlays), and ``theme=False``
    requires that the page sets no ``data-webui-theme`` attribute at all.
    """
    return {
        "path": path,
        "selectors": selectors or {},
        "theme": theme,
        "modern_links": modern_links,
        "banner": banner,
        "allow_errors": allow_errors,
    }


def scenario(name, kind, profile, theme, pages, args=None, banner_overlap=True,
             window_size="1280,900"):
    return {
        "name": name,
        "kind": kind,
        "profile": profile,
        "theme": theme,
        "args": args or [],
        "pages": pages,
        "banner_overlap": banner_overlap,
        "window_size": window_size,
    }


PARENTAL_RULES = [
    "--nvram", "MULTIFILTER_ALL=1",
    "--nvram", "MULTIFILTER_ENABLE=1",
    "--nvram", "MULTIFILTER_MAC=AA:BB:CC:DD:EE:01",
    "--nvram", "MULTIFILTER_DEVICENAME=Test-Laptop",
    "--nvram", "MULTIFILTER_MACFILTER_DAYTIME_V2=<1>",
]

PARENTAL_EMPTY = [
    "--nvram", "MULTIFILTER_ALL=1",
    "--nvram", "MULTIFILTER_ENABLE=",
    "--nvram", "MULTIFILTER_MAC=",
    "--nvram", "MULTIFILTER_DEVICENAME=",
]

IPV6_ENABLED = [
    "--asp",
    "get_ipv6net_array=var ipv6cfgarray = "
    '[["IPv6 Connection Type","Native"],["LAN IPv6 Prefix","2001:db8::/64"],[]]; '
    "var ipv6clientarray = [[]];",
    "--asp", "ipv6_pinholes=var pinholesarray = [[]];",
]

VPN_STATUS = (
    "TITLE,OpenVPN 2.6.3"
    ">HEADER,CLIENT_LIST,Common Name,Real Address,Virtual Address,"
    "Virtual IPv6 Address,Bytes Received,Bytes Sent,Connected Since,"
    "Connected Since (time_t),Username,Client ID,Peer ID,Data Channel Cipher"
    ">CLIENT_LIST,test-client,192.0.2.10:1194,10.8.0.2,,1024,2048,"
    "2026-01-01 00:00:00,1767225600,test-user,1,0,AES-256-GCM"
    ">END"
)

VPN_CONFIGURED = [
    "--feature", "openvpnd=1",
    "--sysinfo", "pid.vpnserver1=1",
    "--sysinfo", "vpnstatus.server.1=" + VPN_STATUS,
]

APP_SELECTORS = {
    ".app_list": selector(min_count=3, min_visible=3),
    ".app_list::after": selector(
        min_count=3,
        min_visible=3,
        content_present=True,
        mask_contains="webui-modern/icons/",
        background_color_not="rgba(0, 0, 0, 0)",
    ),
    ".app_list::before": selector(
        min_count=3,
        min_visible=3,
        background_contains="circle.svg",
    ),
}

PARENTAL_SELECTORS = {
    ".parental_table": selector(count=1, visible=True),
    ".parental_table > tbody > tr": selector(min_count=3, min_visible=3),
    ".parental_table .edit_btn": selector(visible=True),
    ".parental_table .remove_btn": selector(visible=True),
}

PARENTAL_EMPTY_SELECTORS = {
    ".parental_table": selector(count=1, visible=True),
    ".parental_table > tbody > tr > td[colspan]": selector(
        visible=True, text_contains="No data in table."
    ),
}

LOGIN_SELECTORS = {
    "#login_filed": selector(count=1, visible=True),
}

LOGIN_SHORT_SELECTORS = {
    ".div_table.main_field_gap": selector(visible=True, max_top=20),
    "#login_filed": selector(count=1, visible=True),
    "#error_status_field": selector(
        visible=True, text_contains="Invalid username or password"
    ),
    "body.wrapper::after": selector(display="none"),
}

IPV6_EMPTY_SELECTORS = {
    "#ipv6config": selector(text_contains="IPv6 Not enabled."),
    "#ipv6config tr": selector(min_count=2),
}

IPV6_ENABLED_SELECTORS = {
    "#ipv6config": selector(text_contains="Native"),
    "#ipv6config tr": selector(min_count=3),
    '#ipv6clientsblock span[style*="color:#FFCC00"]': selector(
        min_count=1,
        visible=True,
        color="rgb(179, 179, 179)",
        color_not="rgb(255, 204, 0)",
    ),
}

VPN_SECTION_TABLES = (
    "#pptpserver",
    "#ovpnserver1",
    "#ovpnserver2",
    "#ipsecsrv",
    "#wgserver",
    "#ovpnclient1",
    "#ovpnclient2",
    "#ovpnclient3",
    "#ovpnclient4",
    "#ovpnclient5",
    "#vpnc",
    "#wgclient1",
    "#wgclient2",
    "#wgclient3",
    "#wgclient4",
    "#wgclient5",
)
VPN_SECTION_SELECTOR = ", ".join(VPN_SECTION_TABLES)

VPN_INACTIVE_SELECTORS = {
    "#ovpnserver1": selector(count=1, visible=False),
    "#pptpserver": selector(count=1, visible=False),
    "#pptp_Block": selector(count=1, visible=False),
    "#ovpnserver2": selector(count=1, visible=False),
    "#ovpnclient1": selector(count=1, visible=False),
    "#ovpnclient2": selector(count=1, visible=False),
    "#ovpnclient3": selector(count=1, visible=False),
    "#ovpnclient4": selector(count=1, visible=False),
    "#ovpnclient5": selector(count=1, visible=False),
    # The whole page must have no visible VPN section when nothing is running.
    VPN_SECTION_SELECTOR: selector(count=len(VPN_SECTION_TABLES), visible=False),
}

VPN_CONFIGURED_SELECTORS = {
    "#ovpnserver1": selector(visible=True),
    "#ovpnserver1_Block .FormTable_table:first-of-type tr": selector(
        min_count=2, min_visible=2
    ),
}

ADVANCED_SYSTEM_SELECTORS = {
    "#webui_theme_mode_tr": selector(visible=True),
    "#webui_theme_mode": selector(selected_value=MODERN),
}

REGRESSION_SELECTORS = {
    "#mainTable_table": selector(count=1, visible=True),
    "#mainTable_table tr": selector(min_count=1),
}

SCENARIOS = [
    scenario(
        "modern-admin", "modern", "rt-be82u", MODERN,
        [
            page("/index.asp", {".banner1": selector(count=1, visible=True)}),
            page("/APP_Installation.asp", APP_SELECTORS),
            page("/Advanced_System_Content.asp", ADVANCED_SYSTEM_SELECTORS),
            page("/Main_Login.asp", LOGIN_SELECTORS, banner=False),
        ],
    ),
    # Short-viewport error state. Chrome clamps the requested 320x480 window to
    # an effective 500x393 viewport; the separate 320x480 screenshot is the
    # 320px visual check. The fixed pseudo-footer must not paint over the card.
    scenario(
        "modern-login-short-viewport", "modern", "rt-be82u", MODERN,
        [page("/Main_Login.asp", LOGIN_SHORT_SELECTORS, banner=False)],
        args=[
            "--asp",
            'login_error_info={"error_num":0,"error_status":"3",'
            '"last_time_lock_warning":0,"lock_time":0,"page":""}',
        ],
        window_size="320,480",
    ),
    scenario(
        "modern-parental", "modern", "rt-be82u", MODERN,
        [page("/ParentalControl.asp", PARENTAL_SELECTORS)],
        args=PARENTAL_RULES,
    ),
    scenario(
        "modern-parental-empty", "modern", "rt-be82u", MODERN,
        [page("/ParentalControl.asp", PARENTAL_EMPTY_SELECTORS)],
        args=PARENTAL_EMPTY,
    ),
    scenario(
        "modern-ipv6-empty", "modern", "rt-be82u", MODERN,
        [page("/Main_IPV6Status_Content.asp", IPV6_EMPTY_SELECTORS)],
    ),
    scenario(
        "modern-ipv6-enabled", "modern", "rt-be82u", MODERN,
        [page("/Main_IPV6Status_Content.asp", IPV6_ENABLED_SELECTORS)],
        args=IPV6_ENABLED,
    ),
    scenario(
        "modern-ipv6-advanced-disabled", "modern", "rt-be82u", MODERN,
        [page("/Advanced_IPv6_Content.asp",
              {"#ipv6_service": selector(selected_value="disabled")})],
        args=["--nvram", "ipv6_service=disabled"],
    ),
    scenario(
        "modern-ipv6-advanced-dhcp6", "modern", "rt-be82u", MODERN,
        [page("/Advanced_IPv6_Content.asp",
              {"#ipv6_service": selector(selected_value="dhcp6")})],
        args=["--nvram", "ipv6_service=dhcp6"],
    ),
    scenario(
        "modern-vpn-inactive", "modern", "rt-be82u", MODERN,
        [page("/Advanced_VPNStatus.asp", VPN_INACTIVE_SELECTORS)],
    ),
    scenario(
        "modern-vpn-configured", "modern", "rt-be82u", MODERN,
        [page("/Advanced_VPNStatus.asp", VPN_CONFIGURED_SELECTORS)],
        args=VPN_CONFIGURED,
    ),
    # Advanced_System_Content.asp has no #mainTable_table (that id belongs to
    # ParentalControl/AiProtection/YandexDNS).  Its page assertion is the live
    # theme row; the table row count is checked on the two regression pages.
    scenario(
        "modern-regressions", "modern", "rt-be82u", MODERN,
        [
            page("/AiProtection_WebProtector.asp", REGRESSION_SELECTORS),
            page("/YandexDNS.asp", REGRESSION_SELECTORS),
        ],
        args=["--nvram", "wrs_enable=1", "--nvram", "yadns_enable_x=1"],
    ),
    scenario(
        "legacy-admin", "legacy", "rt-be82u", LEGACY,
        [
            page("/index.asp"),
            page("/APP_Installation.asp"),
            page("/Advanced_System_Content.asp"),
            page("/Advanced_VPNStatus.asp"),
            page("/Main_IPV6Status_Content.asp"),
            page("/Advanced_IPv6_Content.asp"),
            page("/Main_Login.asp", LOGIN_SELECTORS, banner=False),
        ],
    ),
    scenario(
        "legacy-regressions", "legacy", "rt-be82u", LEGACY,
        [
            page("/ParentalControl.asp"),
            page("/AiProtection_WebProtector.asp"),
            page("/YandexDNS.asp"),
        ],
        args=[
            "--nvram", "MULTIFILTER_ALL=1",
            "--nvram", "MULTIFILTER_ENABLE=1",
            "--nvram", "MULTIFILTER_MAC=AA:BB:CC:DD:EE:01",
            "--nvram", "MULTIFILTER_DEVICENAME=Test-Laptop",
            "--nvram", "MULTIFILTER_MACFILTER_DAYTIME_V2=<1>",
            "--nvram", "wrs_enable=1",
            "--nvram", "yadns_enable_x=1",
        ],
    ),
    # The ROG builds keep the branded legacy header; its absolute-positioned
    # navigation is a pre-existing layout, so only the standard rt-be82u pages
    # assert banner child overlap.  The ROG login overlay does not set
    # data-webui-theme and logs one preview-only chdom.json error.
    scenario(
        "branded-rog", "branded", "gt-be98-rog", MODERN,
        [
            page("/index.asp", theme=LEGACY),
            page("/Advanced_System_Content.asp", theme=LEGACY),
            page(
                "/Main_Login.asp",
                LOGIN_SELECTORS,
                theme=ANY_THEME,
                modern_links=0,
                banner=False,
                allow_errors=(r"chdom\.json",),
            ),
        ],
        banner_overlap=False,
    ),
]

for feature in ("tuf", "TS_UI", "UI4", "business", "proart"):
    SCENARIOS.append(
        scenario(
            "branded-feature-" + feature, "branded", "rt-be82u", MODERN,
            [page("/Main_Login.asp", LOGIN_SELECTORS, theme=LEGACY,
                  banner=False)],
            args=["--feature", feature + "=1"],
        )
    )

for name, key, value in (
    ("branded-cobrand", "CoBrand", "1"),
    ("branded-gd", "territory_code", "GD/01"),
):
    SCENARIOS.append(
        scenario(
            name, "branded", "rt-be82u", MODERN,
            [page("/Main_Login.asp", LOGIN_SELECTORS, theme=LEGACY,
                  banner=False)],
            args=["--nvram", key + "=" + value],
        )
    )


def find_chrome():
    for candidate in (
        "google-chrome",
        "google-chrome-stable",
        "chromium",
        "chromium-browser",
    ):
        found = shutil.which(candidate)
        if found:
            return found
    return None


def default_modern_links(expected_theme, path):
    if expected_theme != MODERN:
        return 0
    return 1 if path == "/Main_Login.asp" else 3


def add_failure(failures, where, message):
    failures.append(f"{where}: {message}")


def check_selector(failures, where, name, report, spec):
    if not isinstance(report, dict):
        add_failure(failures, where, f"selector {name!r} has no report")
        return
    if report.get("error"):
        add_failure(failures, where, f"selector {name!r} errored: {report['error']}")
        return

    count = report.get("count")
    visible = report.get("visibleCount")
    if "count" in spec and count != spec["count"]:
        add_failure(failures, where, f"{name!r} count {count} != {spec['count']}")
    if "min_count" in spec and (count or 0) < spec["min_count"]:
        add_failure(
            failures, where,
            f"{name!r} count {count} < {spec['min_count']}",
        )
    if spec.get("visible") is True and (visible or 0) < 1:
        add_failure(failures, where, f"{name!r} is not visible")
    if spec.get("visible") is False and (visible or 0) != 0:
        add_failure(
            failures, where,
            f"{name!r} visibleCount {visible}, expected 0",
        )
    if "min_visible" in spec and (visible or 0) < spec["min_visible"]:
        add_failure(
            failures, where,
            f"{name!r} visibleCount {visible} < {spec['min_visible']}",
        )
    if "display" in spec and report.get("display") != spec["display"]:
        add_failure(
            failures, where,
            f"{name!r} display {report.get('display')!r} != {spec['display']!r}",
        )
    if "max_top" in spec:
        top = (report.get("rect") or {}).get("top")
        if not isinstance(top, (int, float)) or top > spec["max_top"]:
            add_failure(
                failures, where,
                f"{name!r} top {top!r} > {spec['max_top']!r}",
            )
    if "text_contains" in spec:
        text = report.get("innerText") or ""
        if spec["text_contains"] not in text:
            add_failure(
                failures, where,
                f"{name!r} text does not contain {spec['text_contains']!r}",
            )
    if "background_contains" in spec:
        value = report.get("backgroundImage") or ""
        if spec["background_contains"] not in value:
            add_failure(
                failures, where,
                f"{name!r} backgroundImage does not contain "
                f"{spec['background_contains']!r} (got {value!r})",
            )
    if "mask_contains" in spec:
        value = report.get("maskImage") or ""
        if spec["mask_contains"] not in value or value == "none":
            add_failure(
                failures, where,
                f"{name!r} maskImage does not contain {spec['mask_contains']!r} "
                f"(got {value!r})",
            )
    if "content_present" in spec:
        value = report.get("content")
        if value in (None, "none"):
            add_failure(failures, where, f"{name!r} has no generated content")
    if "background_color_not" in spec:
        value = report.get("backgroundColor")
        if value == spec["background_color_not"]:
            add_failure(
                failures, where,
                f"{name!r} backgroundColor is {value!r}",
            )
    if "color" in spec and report.get("color") != spec["color"]:
        add_failure(
            failures, where,
            f"{name!r} color {report.get('color')!r} != {spec['color']!r}",
        )
    if "color_not" in spec and report.get("color") == spec["color_not"]:
        add_failure(
            failures, where,
            f"{name!r} color {report.get('color')!r} is the excluded value",
        )
    if "selected_value" in spec:
        value = report.get("selectedValue")
        if value != spec["selected_value"]:
            add_failure(
                failures, where,
                f"{name!r} selectedValue {value!r} != "
                f"{spec['selected_value']!r}",
            )


def check_page(failures, scenario_spec, page_spec, report):
    where = f"{scenario_spec['name']} {page_spec['path']}"
    if not isinstance(report, dict):
        add_failure(failures, where, "missing probe report")
        return
    if report.get("error"):
        add_failure(failures, where, f"probe error: {report['error']}")
        return

    schema_errors = []
    if "overflow" not in report or not isinstance(report["overflow"], bool):
        schema_errors.append("overflow must be a boolean")
    if ("brokenImages" not in report
            or not isinstance(report["brokenImages"], list)
            or not all(isinstance(item, dict) for item in report["brokenImages"])):
        schema_errors.append("brokenImages must be a list of objects")
    if ("errors" not in report
            or not isinstance(report["errors"], list)
            or not all(isinstance(item, dict) for item in report["errors"])):
        schema_errors.append("errors must be a list of objects")
    if schema_errors:
        add_failure(
            failures, where,
            "malformed probe report: " + "; ".join(schema_errors),
        )
        return

    actual_theme = report.get("theme")
    if page_spec["theme"] == ANY_THEME:
        pass
    elif page_spec["theme"] is False:
        if actual_theme is not None:
            add_failure(
                failures, where,
                f"theme attribute {actual_theme!r}, expected none",
            )
    else:
        expected_theme = page_spec["theme"]
        if expected_theme is None:
            expected_theme = scenario_spec["theme"]
        if actual_theme != expected_theme:
            add_failure(
                failures, where,
                f"theme {actual_theme!r} != {expected_theme!r}",
            )

    expected_links = page_spec["modern_links"]
    if expected_links is None:
        if page_spec["theme"] == ANY_THEME:
            add_failure(
                failures, where,
                "ANY_THEME page must set modern_links explicitly; "
                "the implicit 0 fallback is not allowed",
            )
        else:
            expected_theme = (
                page_spec["theme"] if page_spec["theme"] is not None
                else scenario_spec["theme"]
            )
            expected_links = default_modern_links(
                expected_theme, page_spec["path"]
            )
    if expected_links is not None and report.get("modernLinks") != expected_links:
        add_failure(
            failures, where,
            f"modernLinks {report.get('modernLinks')} != {expected_links}",
        )

    if report["overflow"]:
        add_failure(
            failures, where,
            "horizontal overflow "
            f"(scrollWidth {report.get('scrollWidth')} > "
            f"clientWidth {report.get('clientWidth')})",
        )

    broken = report["brokenImages"]
    if broken:
        sources = ", ".join(item.get("src", "?") for item in broken)
        add_failure(failures, where, f"broken visible images: {sources}")

    allowed = page_spec.get("allow_errors") or ()
    for error in report["errors"]:
        message = error.get("message", "")
        if any(re.search(pattern, message) for pattern in allowed):
            continue
        add_failure(
            failures, where,
            f"uncaught {error.get('type', 'error')}: {message}",
        )

    banner_expected = page_spec["banner"]
    if banner_expected is None:
        banner_expected = page_spec["path"] != "/Main_Login.asp"
    banner = report.get("banner") or {}
    if banner_expected:
        if not banner.get("present"):
            add_failure(failures, where, "banner .banner1 is missing")
        else:
            if not banner.get("contained"):
                add_failure(
                    failures, where,
                    "banner children out of bounds: "
                    + ", ".join(banner.get("outOfBounds") or ["?"]),
                )
            if scenario_spec["banner_overlap"] and banner.get("overlaps"):
                pairs = ", ".join(
                    "/".join(pair) for pair in banner.get("overlaps") or []
                )
                add_failure(failures, where, f"banner child overlap: {pairs}")

    selectors = report.get("selectors") or {}
    for name, spec in page_spec["selectors"].items():
        check_selector(failures, where, name, selectors.get(name), spec)


def run_scenario(scenario_spec):
    selectors = []
    for page_spec in scenario_spec["pages"]:
        for name in page_spec["selectors"]:
            if name not in selectors:
                selectors.append(name)

    command = [
        sys.executable,
        str(PREVIEW),
        "--profile", scenario_spec["profile"],
        "--theme", scenario_spec["theme"],
        "--window-size", scenario_spec.get("window_size", "1280,900"),
    ]
    command.extend(scenario_spec["args"])
    for name in selectors:
        command.extend(["--selector", name])
    command.append("--probe")
    command.extend(page_spec["path"] for page_spec in scenario_spec["pages"])

    try:
        proc = subprocess.run(
            command,
            cwd=str(ROOT),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=900,
        )
    except (OSError, subprocess.SubprocessError) as error:
        return False, [], f"could not run preview.py: {error}"

    reports = {}
    skip = False
    noise = []
    for line in proc.stdout.splitlines():
        line = line.strip()
        if not line:
            continue
        if line.startswith("SKIP probe:"):
            skip = True
            continue
        if line.startswith("{"):
            try:
                payload = json.loads(line)
            except ValueError:
                noise.append(line)
                continue
            path = payload.get("page")
            if path in reports:
                noise.append("duplicate report for " + str(path))
            else:
                reports[path] = payload
            continue
        noise.append(line)

    if skip and not reports:
        return True, [], "skip"
    if noise:
        return False, reports, "unexpected preview output: " + "; ".join(noise[:3])
    if proc.returncode != 0:
        detail = (proc.stderr or "").strip().splitlines()
        return False, reports, (
            f"preview.py exited {proc.returncode}"
            + (": " + detail[-1] if detail else "")
        )
    return True, reports, None


def main():
    if not PREVIEW.is_file():
        print(f"FAIL preview: missing {PREVIEW}")
        return 1
    if not find_chrome():
        print("SKIP preview: no headless Chrome")
        return 0

    failures = []
    counts = {"modern": 0, "legacy": 0, "branded": 0}
    pages_checked = 0

    for scenario_spec in SCENARIOS:
        ok, reports, error = run_scenario(scenario_spec)
        if error == "skip":
            print("SKIP preview: no headless Chrome")
            return 0
        if error:
            add_failure(failures, scenario_spec["name"], error)
        if not ok and not reports:
            continue

        for page_spec in scenario_spec["pages"]:
            pages_checked += 1
            counts[scenario_spec["kind"]] += 1
            check_page(
                failures,
                scenario_spec,
                page_spec,
                reports.get(page_spec["path"]),
            )
        extra = sorted(set(reports) - {
            page_spec["path"] for page_spec in scenario_spec["pages"]
        })
        if extra:
            add_failure(
                failures, scenario_spec["name"],
                "unexpected page report(s): " + ", ".join(extra),
            )

    if failures:
        for failure in failures:
            print(f"FAIL preview: {failure}")
        print(
            f"FAIL preview: {len(failures)} failure(s) across "
            f"{pages_checked} real pages"
        )
        return 1

    print(
        f"PASS preview: {pages_checked} real pages in {len(SCENARIOS)} "
        f"scenarios (modern {counts['modern']}, legacy {counts['legacy']}, "
        f"branded {counts['branded']}); theme, CSS links, banner, overflow, "
        "images, selectors and console clean"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
