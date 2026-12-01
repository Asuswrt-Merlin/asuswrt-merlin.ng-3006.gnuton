#!/usr/bin/env bash
#
# Headless visual smoke test for the Legacy/Modern Web UI theme.
#
# Renders two fixtures twice each (legacy baseline and ?theme=modern), reads
# the computed-style JSON written by each fixture, and asserts that:
#   - shell.html: the modern layer replaces the legacy shell textures without
#     breaking readability or the 998px layout.
#   - pages.html: the device-map light cascade (Network Map/AiMesh/QoS) and the
#     System theme row stay dark and readable on top of the existing shell.
#
# Chrome is optional: without it the check prints SKIP and exits 0 so the
# rest of run.sh still works on build machines.
#
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
FIXTURES=(shell pages)
ARTIFACTS="$SCRIPT_DIR/.artifacts"

find_chrome() {
	local candidate
	for candidate in google-chrome google-chrome-stable chromium chromium-browser; do
		if command -v "$candidate" >/dev/null 2>&1; then
			command -v "$candidate"
			return 0
		fi
	done
	return 1
}

CHROME="$(find_chrome || true)"
if [ -z "$CHROME" ]; then
	echo "SKIP visual: no headless Chrome"
	exit 0
fi

for fixture in "${FIXTURES[@]}"; do
	if [ ! -f "$SCRIPT_DIR/fixtures/$fixture.html" ]; then
		echo "FAIL visual: missing fixture $SCRIPT_DIR/fixtures/$fixture.html"
		exit 1
	fi
done

mkdir -p "$ARTIFACTS"
tmp="$(mktemp -d "${TMPDIR:-/tmp}/webui-theme-visual.XXXXXX")"
server_pid=""
cleanup() {
	if [ -n "$server_pid" ]; then
		kill "$server_pid" 2>/dev/null || true
		wait "$server_pid" 2>/dev/null || true
	fi
	rm -rf "$tmp"
}
trap cleanup EXIT

# The fixture and its CSS use root-relative /www/, /images/ and /fonts/ URLs
# (as served by the router), so serve a minimal document root over HTTP.
# file:// would resolve them to the filesystem root, and the rest of the repo
# must not be exposed to the browser.
docroot="$tmp/docroot"
mkdir -p "$docroot"
for fixture in "${FIXTURES[@]}"; do
	cp "$SCRIPT_DIR/fixtures/$fixture.html" "$docroot/$fixture.html"
done
ln -s "$ROOT/release/src/router/www" "$docroot/www"
ln -s "$ROOT/release/src/router/www/images" "$docroot/images"
ln -s "$ROOT/release/src/router/www/fonts" "$docroot/fonts"

port_file="$tmp/port"
python3 - "$docroot" "$port_file" > "$tmp/http.log" 2>&1 <<'PY' &
import functools
import http.server
import socketserver
import sys


class Server(socketserver.TCPServer):
    allow_reuse_address = True


handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=sys.argv[1])
with Server(("127.0.0.1", 0), handler) as httpd:
    with open(sys.argv[2], "w", encoding="utf-8") as handle:
        handle.write(str(httpd.server_address[1]))
    httpd.serve_forever()
PY
server_pid=$!

tries=0
while [ ! -s "$port_file" ] && [ "$tries" -lt 50 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
if [ ! -s "$port_file" ]; then
	echo "FAIL visual: local fixture server did not start"
	exit 1
fi
port="$(cat "$port_file")"
URL_BASE="http://127.0.0.1:$port"

chrome_common() {
	"$CHROME" \
		--headless=new \
		--disable-gpu \
		--no-sandbox \
		--no-first-run \
		--disable-dev-shm-usage \
		--force-device-scale-factor=1 \
		--user-data-dir="$tmp/profile" \
		--virtual-time-budget=4000 \
		"$@"
}

dump_theme() {
	local fixture="$1"
	local theme="$2"
	local output="$3"
	chrome_common --window-size=1280,1200 --dump-dom "$URL_BASE/$fixture.html?theme=$theme" \
		> "$output" 2> "$tmp/$fixture-$theme-dom.log"
}

shoot_theme() {
	local fixture="$1"
	local theme="$2"
	local size="$3"
	local name="$4"
	chrome_common --window-size="$size" --screenshot="$ARTIFACTS/$name.png" \
		"$URL_BASE/$fixture.html?theme=$theme" > /dev/null 2> "$tmp/$name-shot.log"
	[ -s "$ARTIFACTS/$name.png" ]
}

if ! dump_theme shell legacy "$tmp/shell-legacy.html"; then
	echo "FAIL visual: headless Chrome could not render the legacy shell fixture"
	exit 1
fi
if ! dump_theme shell modern "$tmp/shell-modern.html"; then
	echo "FAIL visual: headless Chrome could not render the modern shell fixture"
	exit 1
fi
if ! dump_theme pages legacy "$tmp/pages-legacy.html"; then
	echo "FAIL visual: headless Chrome could not render the legacy pages fixture"
	exit 1
fi
if ! dump_theme pages modern "$tmp/pages-modern.html"; then
	echo "FAIL visual: headless Chrome could not render the modern pages fixture"
	exit 1
fi

# Screenshots are captured before the assertions so a failing check still
# leaves a legacy/modern pair to inspect.
if ! shoot_theme shell legacy 1280,1200 legacy-1280; then
	echo "FAIL visual: could not write the legacy screenshot"
	exit 1
fi
if ! shoot_theme shell modern 1280,1200 modern-1280; then
	echo "FAIL visual: could not write the modern screenshot"
	exit 1
fi
if ! shoot_theme shell modern 1024,1200 modern-1024; then
	echo "FAIL visual: could not write the modern 1024px screenshot"
	exit 1
fi
if ! shoot_theme pages legacy 1280,1200 pages-legacy-1280; then
	echo "FAIL visual: could not write the legacy pages screenshot"
	exit 1
fi
if ! shoot_theme pages modern 1280,1200 pages-modern-1280; then
	echo "FAIL visual: could not write the modern pages screenshot"
	exit 1
fi

echo "INFO visual: screenshots:"
echo "INFO visual:   $ARTIFACTS/legacy-1280.png"
echo "INFO visual:   $ARTIFACTS/modern-1280.png"
echo "INFO visual:   $ARTIFACTS/modern-1024.png"
echo "INFO visual:   $ARTIFACTS/pages-legacy-1280.png"
echo "INFO visual:   $ARTIFACTS/pages-modern-1280.png"

python3 - "$tmp/shell-legacy.html" "$tmp/shell-modern.html" \
	"$tmp/pages-legacy.html" "$tmp/pages-modern.html" <<'PY'
import html
import json
import re
import sys
from pathlib import Path

problems = []


def load(path):
    text = Path(path).read_text(encoding="utf-8", errors="replace")
    match = re.search(r'<pre id="result"[^>]*>(.*?)</pre>', text, re.S)
    if not match:
        print(f"FAIL visual: no #result payload in {path}")
        sys.exit(1)
    payload = html.unescape(match.group(1))
    try:
        return json.loads(payload)
    except json.JSONDecodeError as error:
        print(f"FAIL visual: invalid #result JSON in {path}: {error}")
        sys.exit(1)


def expect(condition, message):
    if not condition:
        problems.append(message)


def parse_rgb(value):
    match = re.match(r"rgba?\(([^)]+)\)", value or "")
    if not match:
        raise ValueError(f"not an rgb() colour: {value!r}")
    parts = [part.strip() for part in match.group(1).split(",")]
    return [float(part) for part in parts[:3]], (float(parts[3]) if len(parts) > 3 else 1.0)


def luminance(channels):
    linear = []
    for channel in channels:
        channel = channel / 255.0
        linear.append(channel / 12.92 if channel <= 0.04045 else ((channel + 0.055) / 1.055) ** 2.4)
    return 0.2126 * linear[0] + 0.7152 * linear[1] + 0.0722 * linear[2]


def contrast_ratio(foreground, background):
    fg, _ = parse_rgb(foreground)
    bg, _ = parse_rgb(background)
    light = max(luminance(fg), luminance(bg))
    dark = min(luminance(fg), luminance(bg))
    return (light + 0.05) / (dark + 0.05)


def background_of(entry):
    return (entry or {}).get("backgroundImage", "")


def mask_of(entry):
    entry = entry or {}
    return f"{entry.get('maskImage', '')} {entry.get('webkitMaskImage', '')}"


def rect_is_visible(entry):
    entry = entry or {}
    width = entry.get("width") or 0
    height = entry.get("height") or 0
    return width > 0 and height > 0


def is_transparent(value):
    try:
        _channels, alpha = parse_rgb(value)
    except ValueError:
        return True
    return alpha == 0


def differs(left, right):
    keys = ("backgroundColor", "backgroundImage", "borderRadius", "color")
    return any((left or {}).get(key) != (right or {}).get(key) for key in keys)


def brightness(value):
    """0-1 perceived brightness (mean sRGB channel).

    WCAG relative luminance under-reports saturated pastels: the legacy
    device-map #759bae reads as a light surface (brightness 0.58) but has a
    relative luminance of 0.30.  Surface light/dark checks use brightness;
    text readability still uses the WCAG contrast ratio below.
    """
    channels, _alpha = parse_rgb(value)
    return sum(channels) / 3.0 / 255.0


def entry_contrast(entry):
    entry = entry or {}
    background = entry.get("bg") or entry.get("backgroundColor") or ""
    try:
        return contrast_ratio(entry.get("color", ""), background)
    except ValueError:
        return None


def entry_brightness(entry):
    entry = entry or {}
    try:
        return brightness(entry.get("bg") or entry.get("backgroundColor") or "")
    except ValueError:
        return None


def colour_channels(entry):
    try:
        channels, _alpha = parse_rgb((entry or {}).get("color", ""))
    except ValueError:
        return None
    return channels


legacy = load(sys.argv[1])
modern = load(sys.argv[2])
pages_legacy = load(sys.argv[3])
pages_modern = load(sys.argv[4])

# Legacy baseline must still be the shipped texture-based shell.
expect(legacy.get("theme") is None, "legacy fixture unexpectedly has data-webui-theme")
expect(
    "middown_bg.png" in background_of(legacy.get("content")),
    f"legacy .content background-image lost middown_bg.png: {background_of(legacy.get('content'))!r}",
)
expect(
    "title_bg.png" in background_of(legacy.get("banner")),
    f"legacy .banner1 background-image lost title_bg.png: {background_of(legacy.get('banner'))!r}",
)
expect(
    "icon_menues.png" in background_of(legacy.get("menuSetting")),
    f"legacy .menu_Setting background-image lost icon_menues.png: "
    f"{background_of(legacy.get('menuSetting'))!r}",
)
expect(
    background_of(legacy.get("iconCheck")) not in ("", "none"),
    f"legacy .icon_check has no background-image: {background_of(legacy.get('iconCheck'))!r}",
)

# Modern shell replaces the textures and repaints the surfaces.
expect(modern.get("theme") == "modern", "modern fixture is missing data-webui-theme=modern")
expect(
    background_of(modern.get("content")) == "none",
    f"modern .content still has a background-image: {background_of(modern.get('content'))!r}",
)
expect(
    background_of(modern.get("banner")) == "none",
    f"modern .banner1 still has a background-image: {background_of(modern.get('banner'))!r}",
)
expect(
    (modern.get("body") or {}).get("backgroundColor")
    != (legacy.get("body") or {}).get("backgroundColor"),
    "modern body background does not differ from legacy",
)
expect(
    (modern.get("formTableTd") or {}).get("backgroundColor")
    != (legacy.get("formTableTd") or {}).get("backgroundColor"),
    "modern .FormTable td background does not differ from legacy",
)
expect(
    (modern.get("inputOption") or {}).get("borderRadius") not in (None, "", "0px"),
    f"modern .input_option has no border radius: {(modern.get('inputOption') or {}).get('borderRadius')!r}",
)
expect(
    differs(modern.get("buttonGen"), legacy.get("buttonGen")),
    "modern .button_gen looks identical to legacy",
)
expect(
    "roboto" in ((modern.get("body") or {}).get("fontFamily") or "").lower(),
    f"modern body font-family does not include Roboto: {(modern.get('body') or {}).get('fontFamily')!r}",
)
expect(
    modern.get("fontsCheck") is True,
    f"modern fixture did not load Roboto via /fonts/: fontsCheck={modern.get('fontsCheck')!r}",
)

# Modern icons must be mask-based, inherit the text colour and stay visible.
modern_menu = modern.get("menuSetting") or {}
modern_menu_mask = mask_of(modern_menu)
expect(
    background_of(modern_menu) == "none",
    f"modern .menu_Setting still paints a sprite background: {background_of(modern_menu)!r}",
)
expect(
    "gear.svg" in modern_menu_mask,
    f"modern .menu_Setting mask does not reference gear.svg: {modern_menu_mask!r}",
)
expect(
    not is_transparent(modern_menu.get("backgroundColor", "")),
    f"modern .menu_Setting background-color is transparent: {modern_menu.get('backgroundColor')!r}",
)
expect(
    rect_is_visible(modern.get("menuSettingRect")),
    f"modern .menu_Setting has no rendered box: {modern.get('menuSettingRect')!r}",
)
expect(
    modern_menu_mask.strip() not in ("", "none"),
    "modern .menu_Setting has an empty mask-image",
)

modern_check = modern.get("iconCheck") or {}
modern_check_mask = mask_of(modern_check)
expect(
    background_of(modern_check) == "none",
    f"modern .icon_check still paints a sprite background: {background_of(modern_check)!r}",
)
expect(
    "check.svg" in modern_check_mask,
    f"modern .icon_check mask does not reference check.svg: {modern_check_mask!r}",
)
expect(
    not is_transparent(modern_check.get("backgroundColor", "")),
    f"modern .icon_check background-color is transparent: {modern_check.get('backgroundColor')!r}",
)
expect(
    rect_is_visible(modern.get("iconCheckRect")),
    f"modern .icon_check has no rendered box: {modern.get('iconCheckRect')!r}",
)

try:
    ratio = contrast_ratio(
        (modern.get("body") or {}).get("color", ""),
        (modern.get("body") or {}).get("backgroundColor", ""),
    )
except ValueError as error:
    problems.append(f"could not compute body contrast: {error}")
else:
    expect(ratio >= 4.5, f"modern body text contrast is {ratio:.2f}:1 (need >= 4.5:1)")

scroll_width = modern.get("scrollWidth")
inner_width = modern.get("innerWidth")
expect(
    isinstance(scroll_width, int) and isinstance(inner_width, int),
    "modern fixture did not report scrollWidth/innerWidth",
)
if isinstance(scroll_width, int) and isinstance(inner_width, int):
    expect(
        scroll_width <= inner_width + 1,
        f"modern shell overflows at 1280px: scrollWidth={scroll_width} innerWidth={inner_width}",
    )

# --------------------------------------------------------------- pages.html
# The legacy device-map.css cascade is still the light pastel table styling.
expect(pages_legacy.get("theme") is None, "legacy pages fixture unexpectedly has data-webui-theme")
for _key, _label in (
    ("tbg", ".tbg"),
    ("topMessage", ".top-messgae"),
    ("title1", ".title1"),
):
    _value = entry_brightness(pages_legacy.get(_key))
    expect(
        _value is not None and _value > 0.4,
        f"legacy {_label} background is not light: brightness={_value!r}",
    )
expect(
    "title-bg.gif" in background_of(pages_legacy.get("title1")),
    f"legacy .title1 lost title-bg.gif: {background_of(pages_legacy.get('title1'))!r}",
)

# Modern repaints every light device-map surface on a dark background.
expect(pages_modern.get("theme") == "modern", "modern pages fixture is missing data-webui-theme=modern")
for _key, _label in (
    ("tbg", ".tbg"),
    ("tbg1", ".tbg1"),
    ("tbg2", ".tbg2"),
    ("tbg3", ".tbg3"),
    ("topMessage", ".top-messgae"),
    ("title1", ".title1"),
    ("status", ".status"),
):
    _value = entry_brightness(pages_modern.get(_key))
    expect(
        _value is not None and _value < 0.35,
        f"modern {_label} background is not dark: brightness={_value!r}",
    )
expect(
    background_of(pages_modern.get("title1")) == "none",
    f"modern .title1 still paints title-bg.gif: {background_of(pages_modern.get('title1'))!r}",
)

# Normal text must reach WCAG AA on its real (effective) background.
for _key, _label in (
    ("tbg", ".tbg"),
    ("tbg1", ".tbg1"),
    ("topMessage", ".top-messgae"),
    ("title1", ".title1"),
    ("status", ".status"),
    ("text", ".text"),
    ("blockBg", ".block_bg"),
    ("formTable", ".FormTable"),
):
    _ratio = entry_contrast(pages_modern.get(_key))
    expect(
        _ratio is not None and _ratio >= 4.5,
        f"modern {_label} text contrast is {_ratio!r} (need >= 4.5:1)",
    )

# Green/red status text stays semantic and legible (AA large threshold).
for _key, _label in (("tbg2", ".tbg2"), ("tbg3", ".tbg3")):
    _ratio = entry_contrast(pages_modern.get(_key))
    expect(
        _ratio is not None and _ratio >= 3.5,
        f"modern {_label} status contrast is {_ratio!r} (need >= 3.5:1)",
    )
_green = colour_channels(pages_modern.get("tbg2"))
expect(
    _green is not None and _green[1] == max(_green) and max(_green) - min(_green) >= 40,
    f"modern .tbg2 is no longer green: {_green!r}",
)
_red = colour_channels(pages_modern.get("tbg3"))
expect(
    _red is not None and _red[0] == max(_red) and max(_red) - min(_red) >= 40,
    f"modern .tbg3 is no longer red: {_red!r}",
)

# The legacy light .input/.button controls are replaced and readable.
for _key, _label in (("input", ".input"), ("button", ".button")):
    expect(
        differs(pages_modern.get(_key), pages_legacy.get(_key)),
        f"modern {_label} looks identical to legacy",
    )
    _ratio = entry_contrast(pages_modern.get(_key))
    expect(
        _ratio is not None and _ratio >= 4.5,
        f"modern {_label} text contrast is {_ratio!r} (need >= 4.5:1)",
    )

# Network Map / AiMesh band chip: legacy is the bright cyan block.
_band_legacy = entry_brightness(pages_legacy.get("bandBlock"))
expect(
    _band_legacy is not None and _band_legacy > 0.5,
    f"legacy .band_block is not the bright cyan chip: brightness={_band_legacy!r}",
)
# Modern turns it into a dark chip with an accent ring, readable inner label
# even though the page JS writes style="color:#000" on the span.
_band_modern = entry_brightness(pages_modern.get("bandBlock"))
expect(
    _band_modern is not None and _band_modern < 0.35,
    f"modern .band_block is not dark: brightness={_band_modern!r}",
)
expect(
    differs(pages_modern.get("bandBlock"), pages_legacy.get("bandBlock")),
    "modern .band_block looks identical to legacy",
)
_band_ratio = entry_contrast(pages_modern.get("bandBlockText"))
expect(
    _band_ratio is not None and _band_ratio >= 4.5,
    f"modern .band_block text contrast is {_band_ratio!r} (need >= 4.5:1)",
)

# AiProtection weakness card: legacy light-grey table, modern dark card.
_weak_legacy = entry_brightness(pages_legacy.get("weakness"))
expect(
    _weak_legacy is not None and _weak_legacy > 0.6,
    f"legacy .weakness_status lost its light-grey card: brightness={_weak_legacy!r}",
)
_weak_modern = entry_brightness(pages_modern.get("weakness"))
expect(
    _weak_modern is not None and _weak_modern < 0.35,
    f"modern .weakness_status is not dark: brightness={_weak_modern!r}",
)
expect(
    differs(pages_modern.get("weakness"), pages_legacy.get("weakness")),
    "modern .weakness_status looks identical to legacy",
)
for _key, _label in (
    ("weaknessTh", ".weakness_status th"),
    ("weaknessTd", ".weakness_status td"),
):
    _ratio = entry_contrast(pages_modern.get(_key))
    expect(
        _ratio is not None and _ratio >= 4.5,
        f"modern {_label} text contrast is {_ratio!r} (need >= 4.5:1)",
    )
for _key, _label in (
    ("statusNo", ".status_no"),
    ("statusNoRisk", ".status_no_risk"),
    ("statusYes", ".status_yes"),
):
    _ratio = entry_contrast(pages_modern.get(_key))
    expect(
        _ratio is not None and _ratio >= 4.5,
        f"modern {_label} pill text contrast is {_ratio!r} (need >= 4.5:1)",
    )

# The System theme row and its description are rendered and readable.
expect(
    rect_is_visible(pages_modern.get("themeRow")),
    f"modern #webui_theme_mode_tr is not visible: {(pages_modern.get('themeRow') or {}).get('width')!r}"
    f"x{(pages_modern.get('themeRow') or {}).get('height')!r}",
)
expect(
    rect_is_visible(pages_modern.get("themeSelect")),
    f"modern #webui_theme_mode has no rendered box: {(pages_modern.get('themeSelect') or {}).get('width')!r}"
    f"x{(pages_modern.get('themeSelect') or {}).get('height')!r}",
)
_formfont_ratio = entry_contrast(pages_modern.get("formfontdesc"))
expect(
    _formfont_ratio is not None and _formfont_ratio >= 4.5,
    f"modern .formfontdesc contrast is {_formfont_ratio!r} (need >= 4.5:1)",
)
expect(
    differs(pages_modern.get("buttonGen"), pages_legacy.get("buttonGen")),
    "modern pages .button_gen looks identical to legacy",
)
_button_ratio = entry_contrast(pages_modern.get("buttonGen"))
expect(
    _button_ratio is not None and _button_ratio >= 4.5,
    f"modern pages .button_gen text contrast is {_button_ratio!r} (need >= 4.5:1)",
)

pages_scroll = pages_modern.get("scrollWidth")
pages_inner = pages_modern.get("innerWidth")
expect(
    isinstance(pages_scroll, int) and isinstance(pages_inner, int),
    "modern pages fixture did not report scrollWidth/innerWidth",
)
if isinstance(pages_scroll, int) and isinstance(pages_inner, int):
    expect(
        pages_scroll <= pages_inner + 1,
        f"modern pages overflow at 1280px: scrollWidth={pages_scroll} innerWidth={pages_inner}",
    )

if problems:
    for problem in problems:
        print(f"FAIL visual: {problem}")
    sys.exit(1)

pages_ratio = entry_contrast(pages_modern.get("tbg1")) or 0.0
print(
    "PASS visual: legacy textures intact; modern shell flat, dark, readable "
    f"({ratio:.1f}:1 body contrast), Roboto loaded from /fonts/, "
    "text-coloured mask icons render (menu gear, status check), "
    "device-map pages dark/readable "
    f"(green/red status kept, .tbg1 {pages_ratio:.1f}:1), theme row visible, "
    "no horizontal overflow at 1280px"
)
PY
status=$?

if [ "$status" -ne 0 ]; then
	exit "$status"
fi
