# Router test checklist (3006 v1)

These tests require real hardware and a disposable USB drive. Do not run them
on a production router or with production keys.

## Setup

- Flash a build with `RTCONFIG_ADDONS=y`.
- Confirm `nvram get productid` is a supported model (`GT-BE98`, `RT-BE58U`,
  `RT-BE82U`, or `RT-BE82M`).
- Confirm `nvram get addons_enable` is not `0`.
- Prepare an ext4 USB drive; back up important files first.
- Keep a serial console or SSH session available.
- Use a test catalog signed with a disposable test key.

## Boot and storage

1. Boot without USB. The Add-ons menu should show `USB storage disconnected`
   and no mutations.
2. Insert the ext4 drive. The storage/ownership gate should run before
   `.asusrouter`; curated services must not start before manifest verification.
3. Confirm ASUS ipkg apps still start and adopted Entware `rc.unslung`
   services still start.
4. Confirm `/opt/addons` (or `/opt/.merlin-addons`) is root-owned and not
   world-writable after mount.
5. Remove the drive. Curated services should stop before `stop_app()` and the
   UI should mark storage offline.

## Curated lifecycle

1. Refresh the signed test catalog; verify serial/expiry/signature.
2. Install a curated bundle. Watch the job steps and health check.
3. Confirm `current/<id>` and the installed manifest are committed.
4. Power off during apply; on boot the job must be `interrupted`, not
   `succeeded`, and the add-on must not auto-start unverified.
5. Update to a newer version; roll back on failure.
6. Remove and keep data; then purge with typed `DELETE` + reauth.
7. Corrupt a release file; confirm manifest verification blocks start.

## Raw Entware

1. Enable advanced mode with reauth.
2. Install a raw package that does not declare `/opt/etc/init.d/S*`.
3. Confirm the UI says no rollback and no service management.
4. Try a package that declares `S*`; confirm it is blocked.
5. Remove a manager-installed raw package; confirm external packages are not
   touched.
6. Try to update an external package; confirm it stays locked until
   `MANAGE`.

## Firewall/DNS

1. Open a LAN port through a curated manifest; confirm the rule and cleanup.
2. Enable WAN exposure with reauth + `ALLOW`; confirm per-add-on consent.
3. Reject a reserved port and an out-of-subnet `lan_host`.
4. Add a private-zone DNS record; confirm the include survives
   `/jffs/configs/dnsmasq.conf` and `dnsmasq.postconf`.
5. Confirm AP/SDN behavior is either supported or clearly reported as
   router/AP-only.

## Recovery

1. Kill `addon-managerd`; UI shows `manager unavailable`, no mutations.
2. Restart the manager; job state reconciles by id.
3. Fill JFFS to the block threshold; destructive operations are refused.
4. Reset manager state with `RESET`; packages/data remain, owned rules are
   removed or reported.
5. Export diagnostics; confirm no passwords, keys, tokens, or client IPs.

## USB Application interaction

1. Change USB Application storage to another drive.
2. Confirm Add-ons detects the storage-identity change, does not auto-start
   from the new empty folder, and requires adoption/change-storage.
3. Confirm old data is not deleted.
