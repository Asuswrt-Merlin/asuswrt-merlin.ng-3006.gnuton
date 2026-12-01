#!/usr/bin/env python3
"""Static checks for the Web UI Legacy/Modern theme (issue #49).

Dependency-free (Python stdlib only).  Every check prints "PASS <name>: <detail>",
"FAIL <name>: <detail>" or "SKIP <name>: <detail>" lines so that run.sh can
aggregate the result.

Check names: nvram, asp, state, css, tokens, icons, dict-static.
"static" means all of them; "dict" is an alias for dict-static here (run.sh
combines it with the real LnxDictPrep pipeline).
"""

import argparse
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WWW = ROOT / "release/src/router/www"
MODERN_DIR = WWW / "css/webui-modern"
MODERN_FILES = (
    "webui-modern.css",
    "webui-modern-icons.css",
    "webui-modern-pages.css",
)
ICON_DIR = WWW / "images/webui-modern/icons"
ICON_CSS = MODERN_DIR / "webui-modern-icons.css"
LEGACY_ICON_CSS = WWW / "css/icon.css"
LEGACY_INDEX_CSS = WWW / "index_style.css"
MIN_ICONS = 14
MAX_ICON_BYTES = 4096
TOKEN_FILES = (WWW / "css/color-table.css",)
STATE = WWW / "state.js"
DEFAULTS = ROOT / "release/src/router/shared/defaults.c"
ASP = WWW / "Advanced_System_Content.asp"
DICT_KEYS = ("WebUI_theme_legacy", "WebUI_theme_modern", "WebUI_theme_mode_desc")
EXPECTED_DICTS = 25
SCOPE = 'html[data-webui-theme="modern"]'
ALL_CHECKS = ("nvram", "asp", "state", "css", "tokens", "icons", "dict-static")
FORBIDDEN_CSS = ("@import", "http://", "https://", "javascript:", "expression(", "behavior:")
SIZE_BUDGET = 49152
FAILURES = 0


class CheckError(Exception):
    """A CSS parse error with a human-readable message."""


def rel(path):
    return str(path.relative_to(ROOT))


def read_text(path):
    return path.read_text(encoding="utf-8", errors="replace")


def line_of(text, pos):
    return text.count("\n", 0, pos) + 1


def report(name, problems, detail):
    global FAILURES
    if problems:
        FAILURES += len(problems)
        for problem in problems:
            print(f"FAIL {name}: {problem}")
    else:
        print(f"PASS {name}: {detail}")


# ---------------------------------------------------------------------------
# Small CSS scanner.  Strings are kept (selectors need their quoted values)
# but skipped while looking for structural characters.
# ---------------------------------------------------------------------------


def strip_comments(text):
    """Replace /* ... */ comments with spaces, preserving newlines."""
    out = []
    i = 0
    n = len(text)
    while i < n:
        if text.startswith("/*", i):
            end = text.find("*/", i + 2)
            if end < 0:
                raise CheckError("unterminated /* comment")
            out.append("\n" * text.count("\n", i, end + 2))
            i = end + 2
        elif text[i] in "\"'":
            quote = text[i]
            j = i + 1
            while j < n:
                if text[j] == "\\":
                    j += 2
                    continue
                if text[j] == quote:
                    j += 1
                    break
                j += 1
            else:
                raise CheckError("unterminated quoted string")
            out.append(text[i:j])
            i = j
        else:
            out.append(text[i])
            i += 1
    return "".join(out)


def parse_rules(text):
    """Return style rules with their declaration bodies.

    Only @media/@supports block at-rules are accepted, and style rules may
    not be nested inside style rules (plain CSS, no preprocessor).
    """
    rules = []
    stack = []
    stmt_start = 0
    i = 0
    n = len(text)
    while i < n:
        char = text[i]
        if char in "\"'":
            quote = char
            i += 1
            while i < n:
                if text[i] == "\\":
                    i += 2
                    continue
                if text[i] == quote:
                    i += 1
                    break
                i += 1
            else:
                raise CheckError("unterminated quoted string")
            continue
        if char == "{":
            prelude = text[stmt_start:i].strip()
            line = line_of(text, stmt_start)
            if not prelude:
                raise CheckError(f"empty rule prelude at line {line}")
            if prelude.startswith("@"):
                match = re.match(r"@([-\w]+)", prelude)
                name = match.group(1).lower() if match else "?"
                if name not in ("media", "supports"):
                    raise CheckError(
                        f"at-rule @{name} at line {line} is not allowed (only @media/@supports)"
                    )
                if stack and stack[-1]["kind"] == "style":
                    raise CheckError(f"at-rule @{name} at line {line} is nested inside a style rule")
                stack.append({"kind": "at"})
            else:
                if stack and stack[-1]["kind"] == "style":
                    raise CheckError(f"nested style rule at line {line}")
                rule = {"selector": prelude, "line": line, "body_start": i + 1}
                rules.append(rule)
                stack.append({"kind": "style", "rule": rule})
            stmt_start = i + 1
        elif char == "}":
            if not stack:
                raise CheckError(f"unbalanced '}}' at line {line_of(text, i)}")
            block = stack.pop()
            if block["kind"] == "style":
                rule = block["rule"]
                rule["body"] = text[rule.pop("body_start") : i]
            stmt_start = i + 1
        elif char == ";":
            # Declarations live inside style blocks and are not statements.
            if not (stack and stack[-1]["kind"] == "style"):
                statement = text[stmt_start:i].strip()
                if statement:
                    if statement.startswith("@"):
                        match = re.match(r"@([-\w]+)", statement)
                        name = match.group(1) if match else "?"
                        raise CheckError(f"at-rule @{name} statement is not allowed")
                    raise CheckError(
                        f"unexpected statement outside a rule at line {line_of(text, stmt_start)}: "
                        f"{statement[:40]!r}"
                    )
                stmt_start = i + 1
        i += 1
    if stack:
        raise CheckError(f"unbalanced '{{' ({len(stack)} unclosed block(s))")
    trailing = text[stmt_start:].strip()
    if trailing:
        raise CheckError(f"trailing content after the last rule: {trailing[:40]!r}")
    return rules


def split_selector_list(selector):
    """Split on top-level commas, respecting strings, () and []."""
    parts = []
    start = 0
    depth = 0
    i = 0
    while i < len(selector):
        char = selector[i]
        if char in "\"'":
            quote = char
            i += 1
            while i < len(selector):
                if selector[i] == "\\":
                    i += 2
                    continue
                if selector[i] == quote:
                    i += 1
                    break
                i += 1
            continue
        if char in "([":
            depth += 1
        elif char in ")]":
            depth = max(0, depth - 1)
        elif char == "," and depth == 0:
            parts.append(selector[start:i])
            start = i + 1
        i += 1
    parts.append(selector[start:])
    return [part.strip() for part in parts if part.strip()]


def iter_urls(text):
    """Yield (start, end, raw_target) for every url(...) in text."""
    for match in re.finditer(r"url\s*\(", text, re.I):
        start = match.start()
        i = match.end()
        quote = None
        while i < len(text):
            char = text[i]
            if quote:
                if char == "\\":
                    i += 2
                    continue
                if char == quote:
                    quote = None
            else:
                if char in "\"'":
                    quote = char
                elif char == ")":
                    break
            i += 1
        raw = text[match.end() : i].strip()
        if len(raw) >= 2 and raw[0] == raw[-1] and raw[0] in "\"'":
            raw = raw[1:-1].strip()
        yield start, i + 1, raw


def mask_urls(text):
    """Blank url(...) payloads so protocol checks do not flag data: URIs."""
    chars = list(text)
    for start, end, _ in iter_urls(text):
        for i in range(start, end):
            if chars[i] != "\n":
                chars[i] = " "
    return "".join(chars)


def neutralize_data_urls(text):
    """Blank the payload of data: urls before structural CSS parsing.

    Unquoted data: URIs may legally contain ';' and '}' (for example an inline
    SVG with a style block).  Replacing the payload with spaces keeps the
    scanner from treating those characters as CSS structure.  The original
    text is still used for !important and url() resolution; data: targets are
    skipped there anyway.
    """
    chars = list(text)
    for start, end, raw in iter_urls(text):
        if not raw.lower().startswith("data:"):
            continue
        payload_start = text.find("(", start) + 1
        for i in range(payload_start, end - 1):
            if chars[i] != "\n":
                chars[i] = " "
    return "".join(chars)


def iter_var_calls(text):
    """Yield (arguments, position) for every var(...) including nested ones."""
    for match in re.finditer(r"var\s*\(", text):
        start = match.end()
        depth = 1
        i = start
        while i < len(text):
            char = text[i]
            if char == "(":
                depth += 1
            elif char == ")":
                depth -= 1
                if depth == 0:
                    break
            i += 1
        yield text[start:i], match.start()


# ---------------------------------------------------------------------------
# CSS layer
# ---------------------------------------------------------------------------


def load_css():
    """Parse the modern CSS layer once for the css and tokens checks."""
    result = {
        "parsed": [],
        "problems": [],
        "files": 0,
        "selectors": 0,
        "urls": 0,
        "important": 0,
        "unjustified": 0,
        "size": 0,
    }

    for name in MODERN_FILES:
        path = MODERN_DIR / name
        if not path.is_file():
            result["problems"].append(f"missing {rel(path)} (expected before T4/T5)")

    if not MODERN_DIR.is_dir():
        return result

    files = sorted(MODERN_DIR.glob("*.css"))
    if not files and result["problems"]:
        return result

    result["files"] = len(files)
    result["size"] = sum(path.stat().st_size for path in files)

    for path in files:
        raw = read_text(path)
        try:
            code = strip_comments(raw)
            structure = neutralize_data_urls(code)
            rules = parse_rules(structure)
        except CheckError as error:
            result["problems"].append(f"{rel(path)}: {error}")
            continue
        result["parsed"].append((path, raw, code, rules))

        # Every selector must be scoped to the modern attribute.
        for rule in rules:
            for selector in split_selector_list(rule["selector"]):
                result["selectors"] += 1
                if not selector.startswith(SCOPE):
                    result["problems"].append(
                        f"{rel(path)}:{rule['line']}: selector is not scoped: {selector!r} "
                        f'(must start with {SCOPE})'
                    )

        # Forbidden constructs.  url() payloads are masked so an inline SVG
        # data: URI with its xmlns="http://www.w3.org/2000/svg" is not flagged.
        masked = mask_urls(code).lower()
        for token in FORBIDDEN_CSS:
            pos = masked.find(token)
            if pos >= 0:
                result["problems"].append(
                    f"{rel(path)}:{line_of(masked, pos)}: forbidden token {token!r}"
                )

        # Every local url() target must resolve.
        for start, _end, target in iter_urls(code):
            result["urls"] += 1
            if not target:
                continue
            lowered = target.lower()
            if lowered.startswith("javascript:"):
                result["problems"].append(
                    f"{rel(path)}:{line_of(code, start)}: forbidden javascript: url() target"
                )
                continue
            if lowered.startswith(("data:", "#", "//", "http://", "https://")):
                continue
            clean = target.split("#", 1)[0].split("?", 1)[0]
            if not clean:
                continue
            if clean.startswith("/"):
                resolved = WWW / clean.lstrip("/")
            else:
                resolved = path.parent / clean
            if not resolved.is_file():
                result["problems"].append(
                    f"{rel(path)}:{line_of(code, start)}: url() target not found: {target!r}"
                )

        # !important is allowed but must carry a reason comment.  Non-gating.
        lines = raw.splitlines()
        for match in re.finditer(r"!\s*important", code, re.I):
            result["important"] += 1
            line = line_of(code, match.start())
            same_line = line - 1 < len(lines) and "/*" in lines[line - 1]
            previous_line = line >= 2 and "/*" in lines[line - 2]
            if same_line or previous_line:
                continue
            result["unjustified"] += 1
            print(
                f"INFO css: {rel(path)}:{line}: !important without a comment "
                "on the same or previous line"
            )

        # The modern layer must not reference fonts that are not shipped.
        for rule in rules:
            for match in re.finditer(r"font-family\s*:\s*([^;}]+)", rule["body"], re.I):
                value = match.group(1).strip()
                lowered = value.lower()
                if "roboto condensed" in lowered or re.search(r"\brog", lowered):
                    result["problems"].append(
                        f"{rel(path)}:{rule['line']}: forbidden font-family {value!r} "
                        "(ROG-only font, not shipped for modern mode)"
                    )

    if result["size"] >= SIZE_BUDGET:
        result["problems"].append(
            f"modern CSS layer is {result['size']} bytes; budget is < {SIZE_BUDGET} bytes"
        )

    # Regression guards for the visual-QA review. These are text-level because
    # the current visual fixture does not render the status panel, VLAN page or
    # Parental Controls table yet.
    pages_path = MODERN_DIR / "webui-modern-pages.css"
    base_path = MODERN_DIR / "webui-modern.css"
    if pages_path.is_file() and base_path.is_file():
        pages = read_text(pages_path)
        base = read_text(base_path)
        if "#phy_ports .port_status_bg" not in pages:
            result["problems"].append(
                "port rules must be scoped to #phy_ports so the VLAN page keeps its grid"
            )
        if re.search(r'html\[data-webui-theme="modern"\]\s+\.hint-color\s*\{', pages):
            result["problems"].append(
                "global .hint-color must stay a warning colour; scope the muted rule"
            )
        if "#mainTable_table .hint-color" not in pages:
            result["problems"].append(
                "Parental Controls .hint-color muted rule is missing"
            )
        if ".FormTable td span:not([class])" not in base:
            result["problems"].append(
                "FormTable unclassed span reset is missing"
            )
        split = re.search(
            r'html\[data-webui-theme="modern"\] \.menu_Split\s*\{([^}]*)\}', base
        )
        if not split or "box-sizing: border-box" not in split.group(1):
            result["problems"].append(
                ".menu_Split must use box-sizing: border-box"
            )
        if ".modern_switch" not in base:
            result["problems"].append(
                "modern switch styles are missing from webui-modern.css"
            )

    switch_path = WWW / "switcherplugin/jquery.iphone-switch.js"
    if switch_path.is_file():
        switch = read_text(switch_path)
        if 'window.webuiTheme && window.webuiTheme.mode === "modern"' not in switch:
            result["problems"].append(
                "jquery.iphone-switch.js is missing the modern-mode branch"
            )
        if ".modern_switch" not in switch:
            result["problems"].append(
                "jquery.iphone-switch.js does not render .modern_switch"
            )

    return result


def css_detail(result):
    return (
        f"{result['files']} files, {result['size'] / 1024:.1f} KiB "
        f"(< {SIZE_BUDGET / 1024:.0f} KiB), {result['selectors']} selectors scoped, "
        f"{result['urls']} url() targets, {result['important']} !important "
        f"({result['unjustified']} without adjacent comment)"
    )


# ---------------------------------------------------------------------------
# Tokens / fonts
# ---------------------------------------------------------------------------


def check_tokens(parsed_css):
    if not parsed_css:
        print("SKIP tokens: no webui-modern CSS yet")
        return

    problems = []
    defined = set()
    for path in TOKEN_FILES:
        if path.is_file():
            defined.update(re.findall(r"(--[-\w]+)\s*:", read_text(path)))

    for _path, _raw, code, _rules in parsed_css:
        defined.update(re.findall(r"(--[-\w]+)\s*:", code))

    used = 0
    with_fallback = 0
    for path, _raw, code, _rules in parsed_css:
        for arguments, position in iter_var_calls(code):
            used += 1
            match = re.match(r"\s*(--[-\w]+)\s*(,|$)", arguments)
            if not match:
                problems.append(f"{rel(path)}:{line_of(code, position)}: malformed var()")
                continue
            name = match.group(1)
            if match.group(2) == ",":
                with_fallback += 1
            elif name not in defined:
                problems.append(
                    f"{rel(path)}:{line_of(code, position)}: var({name}) is not defined "
                    "in the modern CSS or the token files and has no fallback"
                )

    report(
        "tokens",
        problems,
        f"{used} var() uses ({with_fallback} with fallback), all others defined",
    )


# ---------------------------------------------------------------------------
# state.js
# ---------------------------------------------------------------------------

REGEX_PRECEDING_KEYWORDS = {
    "return",
    "typeof",
    "case",
    "in",
    "of",
    "new",
    "delete",
    "void",
    "instanceof",
    "do",
    "else",
    "yield",
    "await",
}


def _skip_js_string(text, start, quote, limit):
    i = start + 1
    while i < limit:
        char = text[i]
        if char == "\\":
            i += 2
            continue
        if char == quote:
            return i + 1
        if char == "\n":
            return i
        i += 1
    return limit


def _skip_js_template(text, start, limit):
    i = start + 1
    while i < limit:
        char = text[i]
        if char == "\\":
            i += 2
            continue
        if char == "`":
            return i + 1
        i += 1
    return limit


def _skip_js_regex(text, start, limit):
    i = start + 1
    in_class = False
    while i < limit:
        char = text[i]
        if char == "\\":
            i += 2
            continue
        if char == "[":
            in_class = True
        elif char == "]":
            in_class = False
        elif char == "/" and not in_class:
            i += 1
            while i < limit and (text[i].isalpha() or text[i].isdigit()):
                i += 1
            return i
        elif char == "\n":
            return start + 1
        i += 1
    return start + 1


def js_brace_depth_at(text, offset):
    """Return the JS brace depth at offset.

    This is a small scanner for state.js, not a full JavaScript parser.  It
    skips strings, template literals, line/block comments and regex literals.
    Regex detection uses the usual previous-token heuristic; it is correct for
    state.js, but exotic nesting (for example a template literal inside
    another template's ${} expression) is not modelled.
    """
    depth = 0
    i = 0
    limit = min(len(text), offset)
    previous_type = "start"
    previous_char = ""
    previous_word = ""

    while i < limit:
        char = text[i]
        if char.isspace():
            i += 1
            continue
        if text.startswith("//", i):
            newline = text.find("\n", i)
            i = limit if newline < 0 else min(newline + 1, limit)
            continue
        if text.startswith("/*", i):
            end = text.find("*/", i + 2)
            i = limit if end < 0 else min(end + 2, limit)
            continue
        if char in "\"'":
            i = _skip_js_string(text, i, char, limit)
            previous_type = "value"
            continue
        if char == "`":
            i = _skip_js_template(text, i, limit)
            previous_type = "value"
            continue
        if char == "/":
            regex_allowed = (
                previous_type == "start"
                or (
                    previous_type == "punct"
                    and previous_char in "(,=:[!&|?{};+-*%<>~^"
                )
                or (
                    previous_type == "keyword"
                    and previous_word in REGEX_PRECEDING_KEYWORDS
                )
            )
            if regex_allowed:
                i = _skip_js_regex(text, i, limit)
                previous_type = "value"
                continue
            previous_type = "punct"
            previous_char = "/"
            i += 1
            continue
        if char == "{":
            depth += 1
            previous_type = "punct"
            previous_char = char
            i += 1
            continue
        if char == "}":
            depth -= 1
            previous_type = "punct"
            previous_char = char
            i += 1
            continue
        if char.isalpha() or char in "_$":
            end = i + 1
            while end < limit and (text[end].isalnum() or text[end] in "_$"):
                end += 1
            word = text[i:end]
            if word in REGEX_PRECEDING_KEYWORDS:
                previous_type = "keyword"
                previous_word = word
            else:
                previous_type = "value"
            i = end
            continue
        if char.isdigit():
            end = i + 1
            while end < limit and (text[end].isalnum() or text[end] in "._"):
                end += 1
            previous_type = "value"
            i = end
            continue
        previous_type = "punct"
        previous_char = char
        i += 1

    return depth


def check_state():
    if not STATE.is_file():
        report("state", [f"missing {rel(STATE)}"], "")
        return

    text = read_text(STATE)
    problems = []
    start_marker = "/* WEBUI_THEME_START */"
    end_marker = "/* WEBUI_THEME_END */"
    start = text.find(start_marker)
    end = text.find(end_marker)
    paths = []
    start_line = 0

    if start < 0:
        problems.append(f"missing {start_marker} marker")
    if end < 0:
        problems.append(f"missing {end_marker} marker")
    if start >= 0 and end >= 0 and end < start:
        problems.append(f"{end_marker} appears before {start_marker}")

    prelude = "_webuiThemeRequestedModern"
    prelude_pos = text.find(prelude)
    if prelude_pos < 0:
        problems.append(f"missing prelude variable {prelude}")
    elif start >= 0 and prelude_pos > start:
        problems.append(f"{prelude} must be declared before {start_marker}")

    # The prelude must not embed the raw nvram value: for normal page requests
    # ej_nvram_get() (httpd/web.c) writes a bare backslash, so a stored value
    # ending in '\' escapes the closing quote and every page loading state.js
    # fails with a syntax error.  nvram_match() emits a fixed "1" on a match
    # and "" otherwise, so no user data reaches the JS source.
    if 'nvram_get("webui_theme_mode")' in text:
        problems.append(
            'state.js embeds the raw nvram value: nvram_get("webui_theme_mode") '
            "can end in a backslash and break the JS string (use nvram_match())"
        )
    if not re.search(
        r'nvram_match\(\s*"webui_theme_mode"\s*,\s*"modern"\s*,\s*"1"\s*\)', text
    ):
        problems.append(
            'missing nvram_match("webui_theme_mode", "modern", "1") prelude read'
        )
    # nvram_match() expands to 1 or "", so the tag must be normalised with
    # String() before the comparison; the bare tag inside a JS string literal
    # would expand to """" and be a syntax error.
    if not re.search(r"_webuiThemeRequestedModern\s*=\s*String\(\s*<%", text):
        problems.append(
            f"{prelude} must wrap nvram_match() in String(): the tag expands to "
            '1 or "" and a quoted tag would produce """" (syntax error)'
        )
    prelude_end = text.find("\n", prelude_pos) if prelude_pos >= 0 else -1
    prelude_stmt = text[prelude_pos:prelude_end] if prelude_end > 0 else ""
    if not re.search(r'===\s*"1"', prelude_stmt):
        problems.append(f'{prelude} must compare the String() result with === "1"')

    if start >= 0:
        start_line = line_of(text, start)
        for anchor in ("var isKimetsu", "var isEva"):
            anchor_pos = text.find(anchor)
            if anchor_pos < 0:
                problems.append(f"missing placement anchor {anchor!r} in state.js")
            elif start <= anchor_pos:
                problems.append(
                    f"{start_marker} must come after {anchor!r} "
                    "(insert the block after the CoBrand flags)"
                )
        depth = js_brace_depth_at(text, start)
        if depth != 0:
            problems.append(
                f"{start_marker} is at brace depth {depth}; it must be at top level "
                "(not inside if(isGundam){...} or a function)"
            )

    if start >= 0 and end > start:
        block = text[start:end]
        paths = sorted(set(re.findall(r"/css/webui-modern/[A-Za-z0-9_.-]+\.css", block)))
        if not paths:
            problems.append("theme block injects no /css/webui-modern/*.css path")
        for path in paths:
            if not (WWW / path.lstrip("/")).is_file():
                problems.append(f"injected style path does not exist: {path}")
        if "?v=" in block:
            problems.append("theme block adds a ?v= cache-buster to CSS links (not allowed)")

    # Menu/tab targets must live in data-url, not title: title is the browser
    # tooltip and used to expose internal ASP filenames.
    if not re.search(r'obj\.getAttribute\("data-url"\)', text):
        problems.append('goToPage must read obj.getAttribute("data-url")')
    if len(re.findall(r'data-url="', text)) < 2:
        problems.append("menu and tab markup must emit data-url targets")
    if re.search(r'this\);" title="', text):
        problems.append("menu/tab markup must not put the target URL in title")

    detail = ""
    if start >= 0 and end > start:
        detail = (
            f"markers at lines {start_line}-{line_of(text, end)}, "
            f"{len(paths)} modern CSS paths exist, "
            f'nvram_match("webui_theme_mode", "modern", "1") prelude, no ?v='
        )
    report("state", problems, detail)


# ---------------------------------------------------------------------------
# defaults.c / Advanced_System_Content.asp
# ---------------------------------------------------------------------------


def check_nvram():
    if not DEFAULTS.is_file():
        report("nvram", [f"missing {rel(DEFAULTS)}"], "")
        return

    text = read_text(DEFAULTS)
    match = re.search(r'^\s*\{\s*"webui_theme_mode"\s*,', text, re.M)
    if not match:
        report("nvram", ['no router_defaults[] entry starting with "webui_theme_mode"'], "")
        return

    line_end = text.find("\n", match.start())
    line = text[match.start() :] if line_end < 0 else text[match.start() : line_end]
    problems = []
    if '"legacy"' not in line:
        problems.append('webui_theme_mode default is not "legacy"')
    length = re.search(r"CKN_STR(\d+)", line)
    if not length:
        problems.append("webui_theme_mode has no CKN_STR<N> length class")
    elif int(length.group(1)) < 8:
        problems.append(
            f"webui_theme_mode uses CKN_STR{length.group(1)}; need CKN_STR8 or larger"
        )

    report("nvram", problems, f"webui_theme_mode defaults to legacy, {length.group(0) if length else 'no length class'}")


def extract_js_function(text, name):
    """Return the body of `function name(...) { ... }`, or None."""
    match = re.search(r"\bfunction\s+" + re.escape(name) + r"\s*\(", text)
    if not match:
        return None
    brace = text.find("{", match.end())
    if brace < 0:
        return None

    depth = 0
    i = brace
    n = len(text)
    while i < n:
        char = text[i]
        if text.startswith("//", i):
            newline = text.find("\n", i)
            i = n if newline < 0 else newline + 1
            continue
        if text.startswith("/*", i):
            end = text.find("*/", i + 2)
            i = n if end < 0 else end + 2
            continue
        if char in "\"'`":
            quote = char
            i += 1
            while i < n:
                if text[i] == "\\":
                    i += 2
                    continue
                if text[i] == quote:
                    i += 1
                    break
                i += 1
            continue
        if char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return text[brace + 1 : i]
        i += 1
    return None


def check_asp():
    if not ASP.is_file():
        report("asp", [f"missing {rel(ASP)}"], "")
        return

    text = read_text(ASP)
    problems = []

    row = re.search(r"<tr\b[^>]*\bid\s*=\s*[\"']webui_theme_mode_tr[\"'][^>]*>", text, re.I)
    if not row:
        problems.append('missing <tr id="webui_theme_mode_tr">')
    elif not re.search(r"display\s*:\s*none", row.group(0), re.I):
        problems.append(
            'row webui_theme_mode_tr is not hidden by default (expected style="display:none")'
        )

    if not re.search(r"\bname\s*=\s*[\"']webui_theme_mode[\"']", text):
        problems.append('missing select name="webui_theme_mode"')

    options = set(
        re.findall(
            r"nvram_match\(\s*[\"']webui_theme_mode[\"']\s*,\s*[\"'](legacy|modern)[\"']",
            text,
        )
    )
    for value in ("legacy", "modern"):
        if value not in options:
            problems.append(
                f'option {value!r} is not selected via '
                f'nvram_match("webui_theme_mode", "{value}")'
            )

    init_theme = extract_js_function(text, "init_webui_theme_mode")
    if init_theme is None:
        problems.append("missing function init_webui_theme_mode()")
    elif "webuiTheme.supported" not in init_theme:
        problems.append("init_webui_theme_mode() does not consume webuiTheme.supported")

    initial = extract_js_function(text, "initial")
    if initial is None:
        problems.append("missing function initial()")
    elif "init_webui_theme_mode(" not in initial:
        problems.append("initial() does not call init_webui_theme_mode()")

    report("asp", problems, "row hidden by default, select wired, initial() gates on webuiTheme.supported")


# ---------------------------------------------------------------------------
# Dictionaries (static part)
# ---------------------------------------------------------------------------


def parse_dict_entries(text):
    """Return (key, value, line number) for real, non-commented dict entries."""
    entries = []
    for number, line in enumerate(text.splitlines(), 1):
        stripped = line.lstrip()
        if not stripped or stripped.startswith((";", "#", "//")):
            continue
        match = re.match(r"^([A-Za-z0-9_]+)=(.*)$", line)
        if not match:
            continue
        entries.append((match.group(1), match.group(2), number))
    return entries


def check_dicts():
    files = sorted(path for path in WWW.glob("*.dict") if path.name != "temp.dict")
    if not files:
        report("dict-static", [f"no *.dict files under {rel(WWW)}"], "")
        return

    problems = []
    if len(files) != EXPECTED_DICTS:
        problems.append(
            f"expected {EXPECTED_DICTS} language dicts (excluding temp.dict), found {len(files)}"
        )

    for path in files:
        text = path.read_text(encoding="utf-8-sig", errors="replace")
        entries = parse_dict_entries(text)
        by_key = {}
        for key, value, number in entries:
            by_key.setdefault(key, []).append((value, number))

        for key in DICT_KEYS:
            occurrences = by_key.get(key)
            if not occurrences:
                problems.append(f"{path.name}: missing {key}=")
            elif not any(re.search(r"[^\s]", value) for value, _ in occurrences):
                problems.append(f"{path.name}: {key}= has no non-space value")

        configuration_theme = by_key.get("Configuration_theme")
        if not configuration_theme:
            problems.append(f"{path.name}: missing Configuration_theme=")
        elif not any(re.search(r"[^\s]", value) for value, _ in configuration_theme):
            problems.append(f"{path.name}: Configuration_theme= has no non-space value")

        seen = {}
        for key, _value, number in entries:
            if key in seen:
                problems.append(
                    f"{path.name}:{number}: duplicate key {key} (first at line {seen[key]})"
                )
            else:
                seen[key] = number

    report(
        "dict-static",
        problems,
        f"{len(files)} dicts define {len(DICT_KEYS)} theme keys plus Configuration_theme "
        "with non-empty values, no duplicate keys",
    )


# ---------------------------------------------------------------------------
# Icon pack
# ---------------------------------------------------------------------------


def iter_loose_style_rules(text):
    """Yield (selector, body) for style rules, including block at-rules.

    index_style.css uses @-moz-document, which the strict parse_rules() helper
    rejects.  This scanner only needs the inner style rules, so at-rule blocks
    are simply skipped.
    """
    for match in re.finditer(r"([^{}]+)\{([^{}]*)\}", text):
        selector = match.group(1).strip()
        if not selector or selector.startswith("@"):
            continue
        yield selector, match.group(2)


def image_icon_classes(path, prefix=""):
    """Map class -> selector for rules that paint a background image."""
    text = strip_comments(read_text(path))
    classes = {}
    for selector, body in iter_loose_style_rules(text):
        lowered = body.lower()
        if "url(" not in lowered:
            continue
        if not re.search(r"background(?:-image)?\s*:", lowered):
            continue
        for name in re.findall(r"\.([A-Za-z_][\w-]*)", selector):
            if prefix and not name.startswith(prefix):
                continue
            classes.setdefault(name, selector.strip())
    return classes


def modern_icon_classes(path):
    """Return (raw text, parsed rules, selectors' class names)."""
    raw = read_text(path)
    code = strip_comments(raw)
    structure = neutralize_data_urls(code)
    rules = parse_rules(structure)
    classes = set()
    for rule in rules:
        for selector in split_selector_list(rule["selector"]):
            classes.update(re.findall(r"\.([A-Za-z_][\w-]*)", selector))
    return raw, rules, classes


def check_icons():
    if not ICON_DIR.is_dir():
        report("icons", [f"missing {rel(ICON_DIR)}/ (expected before T6)"], "")
        return

    svgs = sorted(ICON_DIR.glob("*.svg"))
    problems = []
    if len(svgs) < MIN_ICONS:
        problems.append(
            f"{rel(ICON_DIR)}/ has {len(svgs)} SVGs; at least {MIN_ICONS} are required"
        )

    for path in svgs:
        size = path.stat().st_size
        if size >= MAX_ICON_BYTES:
            problems.append(f"{rel(path)}: {size} bytes; keep each icon under {MAX_ICON_BYTES}")
        text = read_text(path)
        try:
            root = ET.fromstring(text)
        except ET.ParseError as error:
            problems.append(f"{rel(path)}: invalid XML: {error}")
            continue
        tag = root.tag.rsplit("}", 1)[-1].lower()
        if tag != "svg":
            problems.append(f"{rel(path)}: root element is <{tag}>, not <svg>")
        if root.attrib.get("viewBox") != "0 0 24 24":
            problems.append(
                f'{rel(path)}: viewBox is {root.attrib.get("viewBox")!r}; expected "0 0 24 24"'
            )
        if "currentColor" not in text:
            problems.append(f"{rel(path)}: does not use currentColor")
        lowered = text.lower()
        if "<script" in lowered or "javascript:" in lowered:
            problems.append(f"{rel(path)}: contains a script or javascript: reference")
        if re.search(r'(?:href|src)\s*=\s*["\']\s*(?:https?:)?//', text, re.I):
            problems.append(f"{rel(path)}: contains an external href/src reference")
        if "url(" in lowered:
            problems.append(f"{rel(path)}: contains a url() reference; icons must be self-contained")

    if not ICON_CSS.is_file():
        problems.append(f"missing {rel(ICON_CSS)}")
        report("icons", problems, "")
        return

    try:
        raw, rules, modern_classes = modern_icon_classes(ICON_CSS)
    except CheckError as error:
        problems.append(f"{rel(ICON_CSS)}: {error}")
        report("icons", problems, "")
        return

    exempt = set()
    for match in re.finditer(r"webui-icon-exempt\s*:\s*([^\n]*)", raw):
        exempt.update(re.findall(r"\.([A-Za-z_][\w-]*)", match.group(1)))

    # index_style.css paints the menu sprites, css/icon.css the check/cancel/
    # eye/add/remove glyphs.  Every class with a background image must either
    # be replaced here or be listed in the documented exemption comment.
    legacy = {}
    for path, prefix, label in (
        (LEGACY_INDEX_CSS, "menu_", "index_style.css"),
        (LEGACY_ICON_CSS, "", "css/icon.css"),
    ):
        try:
            for name, selector in image_icon_classes(path, prefix).items():
                legacy.setdefault(name, (label, selector))
        except CheckError as error:
            problems.append(f"{rel(path)}: {error}")

    for name in sorted(legacy):
        if name in modern_classes or name in exempt:
            continue
        label, selector = legacy[name]
        problems.append(
            f"{label}: {selector} (class .{name}) is not covered by "
            "webui-modern-icons.css and is not in the webui-icon-exempt list"
        )

    for name in sorted(exempt - set(legacy)):
        problems.append(
            f"webui-icon-exempt lists .{name}, but no legacy rule paints a background image for it"
        )

    # Every icon mask target used by the modern layer must exist.
    icon_urls = 0
    for path in sorted(MODERN_DIR.glob("*.css")):
        try:
            code = strip_comments(read_text(path))
        except CheckError as error:
            problems.append(f"{rel(path)}: {error}")
            continue
        for _start, _end, target in iter_urls(code):
            if not target.startswith("/images/webui-modern/icons/"):
                continue
            icon_urls += 1
            resolved = WWW / target.lstrip("/")
            if not resolved.is_file():
                problems.append(f"{rel(path)}: icon mask target not found: {target!r}")

    if icon_urls == 0:
        problems.append("no /images/webui-modern/icons/*.svg mask targets are referenced")

    # The modern icon layer must mask, never re-use a sprite background.
    for rule in rules:
        for match in re.finditer(
            r"(?:^|;)\s*(background(?:-image)?)\s*:\s*([^;}]*)", rule["body"], re.I
        ):
            prop = match.group(1).lower()
            value = match.group(2).strip()
            if "url(" in value.lower():
                problems.append(
                    f"{rel(ICON_CSS)}:{rule['line']}: {prop} uses a sprite/url(); "
                    "modern icons must use mask-image with background-image: none"
                )
            elif prop == "background-image" and re.sub(
                r"\s*!important\s*$", "", value, flags=re.I
            ).strip().lower() != "none":
                problems.append(
                    f"{rel(ICON_CSS)}:{rule['line']}: background-image is {value!r}; "
                    "expected none"
                )

    report(
        "icons",
        problems,
        f"{len(svgs)} SVGs valid (24x24, currentColor, <4 KiB, no scripts/external refs), "
        f"{len(legacy)} legacy icon classes covered ({len(exempt)} exempt), "
        f"{icon_urls} mask url() targets resolve",
    )


# ---------------------------------------------------------------------------
# Entry point
# ---------------------------------------------------------------------------


def main():
    parser = argparse.ArgumentParser(description="Static checks for the Web UI theme")
    parser.add_argument(
        "--only",
        default=None,
        help="comma-separated check names (static, nvram, asp, state, css, tokens, icons, dict-static)",
    )
    args = parser.parse_args()

    selected = list(ALL_CHECKS)
    if args.only:
        names = [name.strip() for name in args.only.split(",") if name.strip()]
        names = ["dict-static" if name == "dict" else name for name in names]
        unknown = [name for name in names if name not in ALL_CHECKS and name != "static"]
        if unknown:
            print(f"error: unknown check(s): {', '.join(unknown)}", file=sys.stderr)
            return 2
        if "static" in names:
            selected = list(ALL_CHECKS)
        else:
            selected = [name for name in ALL_CHECKS if name in names]
    if not selected:
        print("error: no checks selected", file=sys.stderr)
        return 2

    css_result = None
    if "css" in selected or "tokens" in selected:
        css_result = load_css()
    if "css" in selected:
        report("css", css_result["problems"], css_detail(css_result))
    if "tokens" in selected:
        check_tokens(css_result["parsed"])
    if "nvram" in selected:
        check_nvram()
    if "asp" in selected:
        check_asp()
    if "state" in selected:
        check_state()
    if "icons" in selected:
        check_icons()
    if "dict-static" in selected:
        check_dicts()

    return 1 if FAILURES else 0


if __name__ == "__main__":
    sys.exit(main())
