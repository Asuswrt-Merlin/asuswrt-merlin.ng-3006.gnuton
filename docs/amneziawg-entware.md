# Optional AmneziaWG add-on for RT-BE58U

The [william-aqn Entware package](https://github.com/william-aqn/asuswrt-merlin-amneziawg/releases/tag/v1.5.30)
provides AmneziaWG 3.1 through a userspace daemon and adds client and server
pages to the VPN menu. This optional helper runs over SSH outside the firmware
build. The native WireGuard implementation stays unchanged.

## Before installing

Back up profiles, keys and routing rules. Enable JFFS custom scripts and
configs and set up [Entware via amtm](https://github.com/RMerl/asuswrt-merlin.ng/wiki/Entware)
on persistent USB storage. Check compatibility with your firmware first.
The add-on runs third-party scripts as root and can modify JFFS, DNS and
routing. Review the package before installing it.

Copy [install-amneziawg.sh](../scripts/install-amneziawg.sh) to /tmp on the
router and run the following command over SSH.

```sh
sh /tmp/install-amneziawg.sh
```

The helper selects the Entware architecture and verifies the pinned SHA-256
of version 1.5.30-1 before invoking opkg. To use a local copy, pass its
absolute .ipk path as the first argument. Installing mktemp or missing
dependencies may require access to Entware repositories.

Open VPN > AmneziaWG and import the original profile. Verify DNS, routes
and LAN access before enabling autostart. Profiles and VPN Director rules
are not migrated automatically.

The add-on manages subsequent updates independently of this installer and
its pinned hashes. Use its VPN page to check for updates. For diagnostics,
run /jffs/addons/amneziawg/amneziawg.sh with status or diag over SSH.
