#!/bin/sh
# Optional Entware add-on. Run over SSH on RT-BE58U, outside the firmware build.
set -eu
PATH=/opt/bin:/opt/sbin:/usr/sbin:/usr/bin:/sbin:/bin
umask 077
fail() {
	echo "AmneziaWG: $*" >&2
	exit 1
}

opkg=/opt/bin/opkg
addon=/jffs/addons/amneziawg/amneziawg.sh
[ -x "$opkg" ] || fail "Install Entware with amtm first."
[ "$(nvram get jffs2_scripts)" = 1 ] || fail "Enable JFFS custom scripts and configs."
[ -f /usr/sbin/helper.sh ] || fail "Merlin add-on helper missing."
[ ! -e /usr/sbin/awg ] || fail "Upgrade to the firmware without built-in AWG first."
[ ! -e "$addon" ] || fail "Already installed. Use VPN > AmneziaWG to update."
[ ! -e /opt/bin/awg ] || fail "/opt/bin/awg already exists. Check its owner first."

arch=$("$opkg" print-architecture | awk '$1 == "arch" && $2 != "all" && $3+0 > p {p=$3; a=$2} END {print a}')
case "$arch" in
	aarch64-3.10) sha=0b3537135ca2cd250af04ea8363e1d6a6038a539b36dcfc2f0f5e8ed0de748e3 ;;
	armv7-3.2) sha=10bf532e33273df0f7b16f6d7b697e594002aa1f4308e6a192864febd941eb9b ;;
	*) fail "Unsupported Entware architecture: $arch" ;;
esac
pkg=amneziawg_1.5.30-1_${arch}.ipk
url=https://github.com/william-aqn/asuswrt-merlin-amneziawg/releases/download/v1.5.30
if ! command -v mktemp >/dev/null; then
	"$opkg" update
	"$opkg" install coreutils-mktemp
fi
tmp=$(mktemp -d /tmp/awg-install.XXXXXX)
trap 'rm -f "$tmp/$pkg"; rmdir "$tmp"' EXIT
if [ "$#" = 0 ]; then
	curl -fsSL --connect-timeout 15 --max-time 120 --retry 2 "$url/$pkg" -o "$tmp/$pkg"
elif [ "$#" = 1 ]; then
	cp "$1" "$tmp/$pkg"
else
	fail "usage: sh install-amneziawg.sh [local.ipk]"
fi
actual=$(sha256sum "$tmp/$pkg" | awk '{print $1}')
[ "$actual" = "$sha" ] || fail "SHA-256 mismatch. Installation stopped."
"$opkg" install "$tmp/$pkg"
[ -x "$addon" ] && [ -x /opt/amneziawg/amneziawg-go ] || fail "Incomplete installation."
echo "Open VPN > AmneziaWG to import the original .conf and check for updates."
