"""Static checks for the Add-ons WebUI (3006).

These tests do not need router hardware. They enforce the thin-shell model,
the shared menu-tree wiring, the HTTP/API contract strings, the dictionary
parity, and the DOM-safety rules described by docs/addons/webui-spec.md.
"""

from __future__ import annotations

import re
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
WWW = ROOT / "release" / "src" / "router" / "www"
JS = WWW / "js" / "addons.js"
CSS = WWW / "css" / "addons.css"
STATE_JS = WWW / "state.js"
MODULES_MENU = WWW / "require" / "modules" / "menuTree.js"
MENUS = [
    WWW / "require" / "menuTrees" / "menuTree.js",
    WWW / "require" / "menuTrees" / "menuTree_ROG.js",
]
PAGES = {
    "discover": "Apps_Addons.asp",
    "installed": "Apps_Addons_Installed.asp",
    "updates": "Apps_Addons_Updates.asp",
    "activity": "Apps_Addons_Activity.asp",
    "settings": "Apps_Addons_Settings.asp",
}
ADDON_TABS = [
    "Apps_Addons.asp",
    "Apps_Addons_Installed.asp",
    "Apps_Addons_Updates.asp",
    "Apps_Addons_Activity.asp",
    "Apps_Addons_Settings.asp",
]


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8-sig")


def dictionary_keys(path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    for line in read(path).splitlines():
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        values[key] = value
    return values


class AddonsWebUIStaticTests(unittest.TestCase):
    def test_all_five_pages_exist_and_are_thin_shells(self) -> None:
        for page, filename in PAGES.items():
            path = WWW / filename
            self.assertTrue(path.is_file(), f"missing {filename}")
            body = read(path)
            self.assertIn('<main id="addons-main"', body, filename)
            self.assertRegex(
                body,
                rf'data-addons-page="{re.escape(page)}"',
                filename,
            )
            self.assertIn("css/addons.css", body, filename)
            self.assertIn("/js/addons.js", body, filename)
            self.assertEqual(body.count("<main"), 1, filename)
            self.assertNotIn("innerHTML", body, filename)
            self.assertIsNone(
                re.search(r"<script(?![^>]*\bsrc=)[^>]*>", body, re.I),
                f"{filename} has an inline script",
            )
            self.assertIsNone(
                re.search(r"\son[a-z]+\s*=", body, re.I),
                f"{filename} has an inline event handler",
            )

    def test_menu_entries_are_present_in_both_v1_trees(self) -> None:
        for menu in MENUS:
            text = read(menu)
            app = text.find('index: "menu_APP"')
            addons = text.find('index: "menu_Addons"')
            aicloud = text.find('index: "menu_AiCloud"')
            self.assertGreaterEqual(app, 0, menu.name)
            self.assertGreaterEqual(addons, 0, menu.name)
            self.assertGreaterEqual(aicloud, 0, menu.name)
            self.assertLess(app, addons, f"menu_Addons must follow menu_APP in {menu.name}")
            self.assertLess(addons, aicloud, f"menu_Addons must precede menu_AiCloud in {menu.name}")
            block_start = addons
            block_end = text.find("menu_AiCloud", block_start)
            block = text[block_start:block_end]
            for tab in ADDON_TABS:
                self.assertIn(tab, block, f"{tab} missing from {menu.name}")
            self.assertIn("__INHERIT__", block, menu.name)
            self.assertIn('retArray.push("menu_Addons")', text, menu.name)
            self.assertIn("addons_support", text, menu.name)

    def test_shared_menu_module_is_not_edited(self) -> None:
        text = read(MODULES_MENU)
        self.assertNotIn("menu_Addons", text)
        self.assertNotIn("Apps_Addons", text)
        try:
            result = subprocess.run(
                ["git", "diff", "--quiet", "HEAD", "--", str(MODULES_MENU.relative_to(ROOT))],
                cwd=ROOT,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                check=False,
            )
        except OSError:
            return
        if result.returncode in (0, 1):
            self.assertEqual(result.returncode, 0, "www/require/modules/menuTree.js was edited")

    def test_state_has_addons_support_flag(self) -> None:
        text = read(STATE_JS)
        self.assertRegex(text, r"var\s+addons_support\s*=")
        self.assertIn('isSupport("addons")', text)
        self.assertIn('nvram_get("addons_enable")', text)
        self.assertIn("addons_model_support", text)
        for model in ("GT-BE98", "RT-BE58U", "RT-BE82U", "RT-BE82M"):
            self.assertIn(f'"{model}"', text)

    def test_all_pages_use_shared_boot_and_support_gating(self) -> None:
        js = read(JS)
        self.assertIn("function boot()", js)
        self.assertIn('document.addEventListener("DOMContentLoaded", boot)', js)
        self.assertIn("function supportEnabled()", js)
        self.assertIn("function renderGated()", js)
        self.assertIn('main.getAttribute("data-addons-page")', js)
        for filename in PAGES.values():
            body = read(WWW / filename)
            self.assertIn("/js/addons.js", body, filename)
            self.assertNotIn("onload=", body.lower(), filename)
        for menu in MENUS:
            text = read(menu)
            self.assertIn('if(!addons_support)', text, menu.name)
            self.assertIn('retArray.push("menu_Addons")', text, menu.name)

    def test_http_read_only_and_https_mutations(self) -> None:
        js = read(JS)
        self.assertIn("function isSecure()", js)
        self.assertIn('location.protocol === "https:"', js)
        self.assertIn("function canMutate()", js)
        self.assertIn("capabilities.mutations !== true", js)
        self.assertIn("if (!isSecure())", js)
        self.assertIn("A.state.csrf", js)
        self.assertIn("X-Addons-CSRF", js)
        self.assertIn("function httpsUrl()", js)
        self.assertIn("Addons_HTTP_Read_Only", js)
        post = js[js.index("function postJSON"):js.index("function newIdempotencyKey")]
        self.assertIn("if (!isSecure())", post)
        self.assertIn("if (!csrf)", post)
        reauth = js[js.index("function doReauth"):js.index("function consentGate")]
        self.assertIn("if (!isSecure())", reauth)

    def test_javascript_has_no_inline_handlers_or_raw_html(self) -> None:
        text = read(JS)
        self.assertNotIn("innerHTML", text)
        self.assertNotIn("outerHTML", text)
        self.assertNotIn("document.write", text)
        self.assertNotIn("eval(", text)
        self.assertIsNone(
            re.search(r"\bon[a-z]+\s*=", text, re.I),
            "addons.js assigns an inline event handler",
        )
        self.assertNotRegex(text, r"https?://", "addons.js contains a hard-coded URL")
        self.assertNotIn("<iframe", text.lower())

    def test_pages_have_no_third_party_or_embedded_content(self) -> None:
        for filename in PAGES.values():
            body = read(WWW / filename)
            # The XHTML namespace and doctype are not resource URLs.
            cleaned = re.sub(r'xmlns(:\w+)?="[^"]*"', "", body, flags=re.I)
            cleaned = re.sub(r"<!DOCTYPE[^>]*>", "", cleaned, flags=re.I)
            self.assertNotRegex(cleaned, r"https?://", filename)
            self.assertNotIn("<iframe", cleaned.lower(), filename)
            self.assertNotIn("<svg", cleaned.lower(), filename)

    def test_css_has_no_remote_assets_or_svg_data_uris(self) -> None:
        text = read(CSS)
        self.assertNotRegex(text, r"url\(\s*['\"]?https?://", "remote CSS asset")
        self.assertNotRegex(text, r"@import\s+url\(\s*['\"]?https?://", "remote CSS import")
        self.assertNotIn("data:image/svg", text.lower())
        self.assertNotIn("<svg", text.lower())
        self.assertIn("--addons-tap: 44px", text)
        self.assertIn("min-height: var(--addons-tap)", text)
        self.assertIn("@media (max-width: 767px)", text)
        self.assertIn("prefers-reduced-motion", text)
        self.assertIn("prefers-contrast", text)

    def test_api_endpoints_and_csrf_header_are_present(self) -> None:
        text = read(JS)
        self.assertIn("appGet.cgi?hook=addons_state", text)
        self.assertIn('"(" + arg + ")"', text)
        self.assertIn("function unwrapHook", text)
        self.assertIn('hook + "-" + extra.id', text)
        for hook in (
            "addons_catalog",
            "addons_installed",
            "addons_updates",
            "addons_job",
            "addons_settings",
            "addons_raw",
            "addons_detail",
            "addons_entware",
        ):
            self.assertIn(f'"{hook}"', text)
        self.assertIn('"addons.cgi"', text)
        self.assertIn("X-Addons-CSRF", text)
        self.assertIn('"Content-Type"', text)
        self.assertIn('"application/json"', text)

    def test_mutation_envelope_uses_only_contract_fields(self) -> None:
        text = read(JS)
        start = text.index("function buildEnvelope")
        end = text.index("function errorTitle")
        envelope = text[start:end]
        for field in (
            "id",
            "version",
            "idempotency_key",
            "reauth_token",
            "name",
            "ipk_sha256",
            "purge",
            "consent",
            "permissions_hash",
            "manifest_hash",
            "typed",
            "accepted",
            "password",
            "settings",
        ):
            self.assertIn(field, envelope)
        for forbidden in ("command", "shell", "cmd", "exec", "path", "url", "script"):
            self.assertNotIn(f'envelope.{forbidden}', envelope)
        self.assertNotIn("runCommand", text)
        self.assertNotIn("child_process", text)
        self.assertNotIn("exec(", text)

    def test_second_pass_operations_and_shapes(self) -> None:
        text = read(JS)
        for op in (
            "raw.install",
            "raw.update",
            "raw.remove",
            "external.manage",
            "external.unmanage",
            "pause_all",
            "resume_all",
            "state.reset",
        ):
            self.assertIn(f'"{op}"', text, f"missing op {op}")
        self.assertIn("name: pkg.name", text)
        self.assertNotIn("id: pkg.name", text)
        self.assertIn("fields.ipk_sha256 = pkg.ipk_sha256", text)
        self.assertIn("purge: true", text)
        self.assertIn("purge: false", text)
        self.assertIn('submitOperation(s.settings.safe_mode ? "resume_all" : "pause_all"', text)
        self.assertIn('"state.reset"', text)
        self.assertIn('typed: "RESET"', text)
        self.assertIn("normalizeCatalogDetail", text)
        self.assertIn("raw.addon && raw.version", text)
        self.assertIn('(A.route.view === "detail" || A.route.view === "install")', text)
        self.assertIn("normalizeInstalledDetail", text)
        self.assertIn("version_metadata", text)
        self.assertIn("raw.installed", text)
        self.assertIn("raw.log", text)
        self.assertIn("normalizeEntwareData", text)
        self.assertIn("download_master", text)
        self.assertIn("package_count", text)
        self.assertIn("filesystem", text)
        self.assertIn("installed_size", text)
        self.assertIn("blocked_reason", text)
        self.assertIn("init_scripts", text)
        self.assertIn("permission_deltas", text)
        self.assertIn("dependency_changes", text)
        self.assertIn("permissions_added", text)
        self.assertIn("permissions_removed", text)
        self.assertIn("permissions_unchanged", text)
        self.assertIn("dependencies_added", text)
        self.assertIn("disk_delta", text)
        self.assertIn("ipk_sha256", text)
        self.assertIn("storage_candidates", text)
        self.assertIn("entwareCandidateTable", text)
        for hook in ("addons_raw", "addons_detail", "addons_entware"):
            self.assertIn(f'"{hook}"', text)

    def test_https_only_mutations_and_typed_confirmations(self) -> None:
        text = read(JS)
        self.assertIn('location.protocol === "https:"', text)
        self.assertIn("function canMutate", text)
        self.assertIn("if (!isSecure())", text)
        self.assertIn("function doReauth", text)
        for token in ("ALLOW", "RAW", "MANAGE", "DELETE", "REMOVE ENTWARE", "RESET"):
            self.assertIn(token, text, f"missing typed confirmation {token}")

    def test_accessibility_hooks_are_present(self) -> None:
        js = read(JS)
        css = read(CSS)
        self.assertIn("aria-live", js)
        self.assertIn('"tablist"', js)
        self.assertIn("role", js)
        self.assertIn("aria-selected", js)
        self.assertIn("aria-current", js)
        self.assertIn('"alert"', js)
        self.assertIn("addons-sr-only", css)
        self.assertIn("addons-skip", css)
        self.assertIn("focus-visible", css)

    def test_menu_icon_is_available_globally(self) -> None:
        text = read(WWW / "index_style.css")
        self.assertIn(".menu_Addons", text)
        self.assertIn("icon_indexes.png", text)

    def test_dictionary_key_parity_and_english_fallback(self) -> None:
        dicts = sorted(WWW.glob("*.dict"))
        self.assertTrue(dicts)
        en = dictionary_keys(WWW / "EN.dict")
        self.assertGreaterEqual(len([key for key in en if key.startswith("Addons_")]), 400)
        for path in dicts:
            if path.name == "temp.dict":
                continue
            values = dictionary_keys(path)
            self.assertEqual(
                set(values),
                set(en),
                f"dictionary key parity mismatch in {path.name}",
            )
            self.assertEqual(
                len(values),
                len(set(values)),
                f"duplicate keys in {path.name}",
            )
            if path.name != "EN.dict":
                for key, value in en.items():
                    if key.startswith("Addons_"):
                        self.assertEqual(
                            values.get(key),
                            value,
                            f"{path.name} does not have the English fallback for {key}",
                        )
        addons_keys = [key for key in en if key.startswith("Addons_")]
        for key in addons_keys:
            self.assertTrue(en[key], f"empty English value for {key}")


if __name__ == "__main__":
    unittest.main()
