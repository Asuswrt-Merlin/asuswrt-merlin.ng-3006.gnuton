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
cleanup() {
	rm -rf "$tmp"
}
trap cleanup EXIT

URL="file://$FIXTURE"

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
    f"({ratio:.1f}:1 body contrast), no horizontal overflow at 1280px"
)
PY
status=$?

if [ "$status" -ne 0 ]; then
	exit "$status"
fi
