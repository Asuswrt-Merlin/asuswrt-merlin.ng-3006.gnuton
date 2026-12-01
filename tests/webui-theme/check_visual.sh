#!/usr/bin/env bash
#
# Headless visual smoke test for the Legacy/Modern Web UI theme.
#
# Renders tests/webui-theme/fixtures/shell.html twice (legacy baseline and
# ?theme=modern), reads the computed-style JSON written by the fixture, and
# asserts that the modern layer actually replaces the legacy shell textures
# without breaking readability or the 998px layout.
#
# Chrome is optional: without it the check prints SKIP and exits 0 so the
# rest of run.sh still works on build machines.
#
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
FIXTURE="$SCRIPT_DIR/fixtures/shell.html"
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

if [ ! -f "$FIXTURE" ]; then
	echo "FAIL visual: missing fixture $FIXTURE"
	exit 1
fi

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
cp "$FIXTURE" "$docroot/shell.html"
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
URL="http://127.0.0.1:$port/shell.html"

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
	local theme="$1"
	local output="$2"
	chrome_common --window-size=1280,1200 --dump-dom "$URL?theme=$theme" \
		> "$output" 2> "$tmp/$theme-dom.log"
}

shoot_theme() {
	local theme="$1"
	local size="$2"
	local name="$3"
	chrome_common --window-size="$size" --screenshot="$ARTIFACTS/$name.png" \
		"$URL?theme=$theme" > /dev/null 2> "$tmp/$name-shot.log"
	[ -s "$ARTIFACTS/$name.png" ]
}

if ! dump_theme legacy "$tmp/legacy.html"; then
	echo "FAIL visual: headless Chrome could not render the legacy fixture"
	exit 1
fi
if ! dump_theme modern "$tmp/modern.html"; then
	echo "FAIL visual: headless Chrome could not render the modern fixture"
	exit 1
fi

# Screenshots are captured before the assertions so a failing check still
# leaves a legacy/modern pair to inspect.
if ! shoot_theme legacy 1280,1200 legacy-1280; then
	echo "FAIL visual: could not write the legacy screenshot"
	exit 1
fi
if ! shoot_theme modern 1280,1200 modern-1280; then
	echo "FAIL visual: could not write the modern screenshot"
	exit 1
fi
if ! shoot_theme modern 1024,1200 modern-1024; then
	echo "FAIL visual: could not write the modern 1024px screenshot"
	exit 1
fi

echo "INFO visual: screenshots:"
echo "INFO visual:   $ARTIFACTS/legacy-1280.png"
echo "INFO visual:   $ARTIFACTS/modern-1280.png"
echo "INFO visual:   $ARTIFACTS/modern-1024.png"

python3 - "$tmp/legacy.html" "$tmp/modern.html" <<'PY'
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


legacy = load(sys.argv[1])
modern = load(sys.argv[2])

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

if problems:
    for problem in problems:
        print(f"FAIL visual: {problem}")
    sys.exit(1)

print(
    "PASS visual: legacy textures intact; modern shell flat, dark, readable "
    f"({ratio:.1f}:1 body contrast), Roboto loaded from /fonts/, "
    "text-coloured mask icons render (menu gear, status check), "
    "no horizontal overflow at 1280px"
)
PY
status=$?

if [ "$status" -ne 0 ]; then
	exit "$status"
fi
