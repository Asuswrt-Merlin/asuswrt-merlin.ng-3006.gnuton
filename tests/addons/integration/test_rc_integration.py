#!/usr/bin/env python3
"""Static and shell-level checks for the add-on rc/boot integration.

These tests do not need router hardware.  They verify the ordering and guards
in the C sources and exercise the shell permission/marker helpers against fake
directory trees.
"""

import os
import re
import stat
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]

USB_C = "release/src/router/rc/usb.c"
SERVICES_C = "release/src/router/rc/services.c"
FIREWALL_C = "release/src/router/rc/firewall.c"
RC_H = "release/src/router/rc/rc.h"
APP_BASE_LINK = "release/src/router/rom/apps_scripts/app_base_link.sh"
APP_INIT_RUN = "release/src/router/rom/apps_scripts/app_init_run.sh"


def read_source(path):
    return (ROOT / path).read_text(encoding="utf-8")


def extract_shell_function(text, name):
    pattern = re.compile(
        r"^%s\(\)\s*\{.*?^\}\s*$" % re.escape(name),
        re.MULTILINE | re.DOTALL,
    )
    match = pattern.search(text)
    if not match:
        raise AssertionError("shell function %s not found" % name)
    return match.group(0)


def guarded_by_addons(text, index):
    """Best-effort check that a source offset is inside RTCONFIG_ADDONS."""
    before = text[:index]
    last_ifdef = before.rfind("#ifdef RTCONFIG_ADDONS")
    last_ifndef = before.rfind("#ifndef RTCONFIG_ADDONS")
    last_endif = before.rfind("#endif")
    return max(last_ifdef, last_ifndef) > last_endif


class CSourceTests(unittest.TestCase):
    def test_manager_starts_during_start_services(self):
        text = read_source(SERVICES_C)
        start = text.index("start_services(void)")
        end = text.index("start_haveged();", start)
        block = text[start:end]
        self.assertIn("RTCONFIG_ADDONS", block)
        self.assertIn("ADDON_MANAGER_BIN", block)
        self.assertIn("addon-managerd", block)

    def test_manager_stops_on_services_stop(self):
        text = read_source(SERVICES_C)
        start = text.index("stop_services(void)")
        end = text.index("run_custom_script(\"services-stop\"", start)
        block = text[start:end]
        self.assertIn("RTCONFIG_ADDONS", block)
        self.assertIn("addon-managerd", block)

    def test_usb_gate_and_notification_order(self):
        src = read_source(USB_C)
        gate = src.index("addon_manager_gate(mountpoint, dev_name)")
        asusrouter = src.index('"%s/.asusrouter"')
        ready = src.index("addon_manager_storage_ready(mountpoint, dev_name)")
        post_mount = src.index('run_custom_script("post-mount"')

        self.assertLess(gate, asusrouter, "gate must run before .asusrouter")
        self.assertLess(asusrouter, ready, "storage-ready must follow .asusrouter")
        self.assertLess(ready, post_mount, "user post-mount scripts run last")
        self.assertTrue(guarded_by_addons(src, gate))
        self.assertTrue(guarded_by_addons(src, ready))

    def test_usb_stop_hook_precedes_asus_stop_and_umount(self):
        src = read_source(USB_C)
        stop_app = src.index("int stop_app(void)")
        stop_end = src.index("\nvoid usb_notify", stop_app)
        stop_body = src[stop_app:stop_end]
        hook = stop_body.index("addon_manager_storage_stop(")
        app_stop = stop_body.index('system("/usr/sbin/app_stop.sh")')
        self.assertLess(hook, app_stop, "manager stop hook must run before app_stop.sh")
        self.assertTrue(guarded_by_addons(src, stop_app + hook))

        umount = src.index("int umount_mountpoint(struct mntent *mnt, uint flags)")
        stop_call = src.index("stop_app();", umount)
        umount_call = src.index("ret = umount(mnt->mnt_dir);", umount)
        self.assertLess(stop_call, umount_call, "apps must stop before umount")

    def test_firewall_and_nat_reapply_after_firmware_rules(self):
        firewall = read_source(FIREWALL_C)
        fw_custom = firewall.rindex('run_custom_script("firewall-start"')
        fw_hook = firewall.index('addon_manager_firewall_reapply("firewall-start")', fw_custom)
        self.assertLess(fw_custom, fw_hook)
        self.assertTrue(guarded_by_addons(firewall, fw_hook))

        services = read_source(SERVICES_C)
        nat_custom = services.rindex('run_custom_script("nat-start"')
        nat_hook = services.index('addon_manager_firewall_reapply("nat-start")', nat_custom)
        self.assertLess(nat_custom, nat_hook)
        self.assertTrue(guarded_by_addons(services, nat_hook))

    def test_dns_include_follows_custom_config_and_postconf(self):
        src = read_source(SERVICES_C)
        custom = src.index('use_custom_config("dnsmasq.conf","/etc/dnsmasq.conf")')
        postconf = src.index('run_postconf("dnsmasq","/etc/dnsmasq.conf")')
        include = src.index('addon_manager_dns_include("/etc/dnsmasq.conf")', postconf)

        self.assertLess(custom, postconf)
        self.assertLess(postconf, include,
                        "manager include must be appended after custom/postconf")
        self.assertTrue(guarded_by_addons(src, include))

    def test_dns_include_covers_ap_and_rejects_sdn_explicitly(self):
        src = read_source(SERVICES_C)
        ap_start = src.index("void gen_apmode_dnsmasq(void)")
        ap_end = src.index("void start_dnsmasq", ap_start)
        ap_body = src[ap_start:ap_end]
        self.assertIn('addon_manager_dns_include("/etc/dnsmasq.conf")', ap_body)

        # Per-SDN configs are generated in sdn.c.  This rc-side change cannot
        # inject the include before dnsmasq starts, so v1 logs an explicit
        # limit instead of claiming SDN support.
        self.assertIn("addon_manager_dns_sdn_unsupported(sdn_idx)", src)
        self.assertIn("manager DNS is router/AP-only", src)
        self.assertIn("SDN_FEATURE_DNSMASQ", src)

    def test_manager_cli_contract_and_paths(self):
        src = read_source(SERVICES_C)
        header = read_source(RC_H)
        self.assertIn('ADDON_MANAGER_BIN', header)
        self.assertIn('"/usr/sbin/addon-manager"', header)
        self.assertIn('"/var/run/addon-manager.sock"', header)
        self.assertIn('"/jffs/addons/.manager/dnsmasq.d"', header)

        self.assertIn('addon_manager_request("gate"', src)
        self.assertIn('addon_manager_request("storage-ready"', src)
        self.assertIn('addon_manager_request("storage-stop"', src)
        self.assertIn('addon_manager_request("firewall-reapply"', src)
        self.assertIn('\\"op\\":\\"%s\\"', src)
        self.assertIn('\\"request_id\\":\\"rc-%s\\"', src)
        self.assertIn("argv[] = { (char *)ADDON_MANAGER_BIN, (char *)op, (char *)request, NULL }", src)
        self.assertIn("execv(argv[0], argv)", src)
        self.assertIn("addon_manager_run_socket(request, timeout, reply, reply_len)", src)
        self.assertIn('ADDON_MANAGER_SOCKET', src)
        self.assertIn("manager unavailable; continuing legacy startup", src)
        self.assertIn("unavailable or failed", src)
        # CLI status 1 is an error/unavailable, not an explicit deny.  A
        # manager allow=false reply or CLI status 2 with output is a deny.
        self.assertIn("if (allow == 0 || (ret == 2 && reply[0]))", src)
        self.assertIn('\\"ok\\":false', src)

    def test_rc_header_declarations_are_guarded(self):
        header = read_source(RC_H)
        start = header.index("#ifdef RTCONFIG_ADDONS", header.index("run_app_script"))
        end = header.index("#endif /* RTCONFIG_ADDONS */", start)
        block = header[start:end]
        for symbol in (
            "addon_manager_gate",
            "addon_manager_storage_ready",
            "addon_manager_storage_stop",
            "addon_manager_firewall_reapply",
            "addon_manager_dns_include",
        ):
            self.assertIn(symbol, block)


class ShellSourceTests(unittest.TestCase):
    def test_app_base_link_protects_manager_and_package_paths(self):
        src = read_source(APP_BASE_LINK)
        start = src.index("apps_fix_permissions()")
        end = src.index("\n}", start)
        body = src[start:end]

        for path in (
            "$apps_path/addons",
            "$apps_path/.merlin-addons",
            "$apps_path/lib/opkg",
            "$apps_path/etc/init.d",
        ):
            self.assertIn(path, body)
        self.assertIn("-prune", body)
        self.assertIn("chmod 777", body)
        self.assertIn("chown", body)

        self.assertNotIn("chmod -R 777 $APPS_INSTALL_PATH", src)
        self.assertNotIn('chown -R "$user_account":root $APPS_INSTALL_PATH', src)

    def test_app_base_link_permission_helper_on_fake_tree(self):
        src = read_source(APP_BASE_LINK)
        function = extract_shell_function(src, "apps_fix_permissions")
        user = subprocess.check_output(["id", "-un"], text=True).strip()
        group = subprocess.check_output(["id", "-gn"], text=True).strip()

        with tempfile.TemporaryDirectory() as tmp:
            apps = Path(tmp) / "apps"
            protected_dirs = [
                apps / "addons" / "releases",
                apps / ".merlin-addons" / "releases",
                apps / "lib" / "opkg",
                apps / "etc" / "init.d",
            ]
            protected_files = [
                apps / "addons" / "releases" / "payload",
                apps / ".merlin-addons" / "releases" / "payload",
                apps / "lib" / "opkg" / "status",
                apps / "etc" / "init.d" / "S99managed",
            ]
            normal_dirs = [apps / "bin", apps / "etc" / "other"]
            normal_files = [apps / "bin" / "tool", apps / "etc" / "other" / "conf"]

            for directory in protected_dirs + normal_dirs:
                directory.mkdir(parents=True, exist_ok=True)
            for path in protected_files + normal_files:
                path.write_text("x", encoding="utf-8")
            for directory in protected_dirs:
                os.chmod(directory, 0o700)
            for path in protected_files:
                os.chmod(path, 0o600)
            for directory in normal_dirs:
                os.chmod(directory, 0o700)
            for path in normal_files:
                os.chmod(path, 0o600)

            script = "\n".join([
                function,
                'apps_fix_permissions "$1" "$2" "$3"',
            ])
            subprocess.run(
                ["sh", "-c", script, "sh", str(apps), user, group],
                check=True,
            )

            for path in protected_dirs + protected_files:
                mode = stat.S_IMODE(os.stat(path).st_mode)
                expected = 0o700 if path in protected_dirs else 0o600
                self.assertEqual(mode, expected, "%s must not be chmodded" % path)
            for path in normal_dirs + normal_files:
                self.assertEqual(
                    stat.S_IMODE(os.stat(path).st_mode),
                    0o777,
                    "%s should keep legacy world-writable behavior" % path,
                )

    def test_app_init_marker_only_affects_marked_scripts(self):
        src = read_source(APP_INIT_RUN)
        function = extract_shell_function(src, "is_manager_marked")
        self.assertIn('if [ "$2" != "stop" ] && is_manager_marked "$f"; then', src)
        self.assertIn('$nice_cmd sh $s $2', src)
        self.assertIn('sh $s $2', src)
        # rc.unslung is not scanned or skipped by this script.
        self.assertNotIn(".addon-manager/rc.unslung", src)

        with tempfile.TemporaryDirectory() as tmp:
            run_dir = Path(tmp) / "init.d"
            marker_dir = run_dir / ".addon-manager"
            marker_dir.mkdir(parents=True)
            managed = run_dir / "S99managed"
            legacy = run_dir / "S99legacy"
            managed.write_text("#!/bin/sh\n", encoding="utf-8")
            legacy.write_text("#!/bin/sh\n", encoding="utf-8")
            (marker_dir / "S99managed").write_text("managed\n", encoding="utf-8")

            script = "\n".join([
                'ADDON_MANAGER_MARKER_DIR="$1"',
                function,
                'is_manager_marked "$2"; echo $?',
                'is_manager_marked "$3"; echo $?',
            ])
            output = subprocess.check_output(
                ["sh", "-c", script, "sh", str(marker_dir), str(managed), str(legacy)],
                text=True,
            ).split()
            self.assertEqual(output[0], "0")
            self.assertNotEqual(output[1], "0")


if __name__ == "__main__":
    unittest.main()
