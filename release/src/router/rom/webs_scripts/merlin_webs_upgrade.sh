#!/bin/sh

wget_options="-q -t 2 -T 30"
fwsite="https://raw.githubusercontent.com/Asuswrt-Merlin/asuswrt-merlin.ng-3006.gnuton/master/updates"

cfg_trigger="$1"
nvram set webs_state_upgrade=0 # INITIALIZING
nvram set webs_state_error=0

firmware_path="/tmp/linux.trx"

finish_error() {
	nvram set webs_state_error="$1"
	rm -f "$firmware_path" /tmp/wlan_update.txt /tmp/wlan_update.sig
	nvram set webs_state_upgrade=1
	nvram commit
	exit 0
}

rm -f "$firmware_path" /tmp/wlan_update.txt /tmp/wlan_update.sig

/usr/sbin/wget $wget_options "$fwsite/manifest_3006.txt" -O /tmp/wlan_update.txt
download_ret=$?
if [ "$download_ret" = "0" ]; then
	/usr/sbin/wget $wget_options "$fwsite/manifest_3006.txt.sig" -O /tmp/wlan_update.sig
	download_ret=$?
fi
if [ "$download_ret" != "0" ]; then
	echo "---- download manifest/signature failed ----" >> /tmp/webs_upgrade.log
	finish_error 1
fi
if ! /usr/sbin/openssl dgst -sha256 -verify /usr/sbin/merlin_update.pem -signature /tmp/wlan_update.sig /tmp/wlan_update.txt >/dev/null 2>&1; then
	echo "---- manifest signature check failed ----" >> /tmp/webs_upgrade.log
	finish_error 3
fi

productid=$(nvram get productid)
model="$productid#"
variant="default"
echo "$(nvram get rc_support)" | grep -qw rog && variant="rog"
update_line="$(grep "^${model}" /tmp/wlan_update.txt | grep "#VAR${variant}#" | tail -n1)"
if [ -z "$update_line" ]; then
	update_line="$(grep "^${model}" /tmp/wlan_update.txt | grep -v "#VAR" | tail -n1)"
fi

fw_url="$(echo "$update_line" | sed -n 's/.*#URL//p' | sed 's/#.*//')"
fw_sha256="$(echo "$update_line" | sed -n 's/.*#SHA256//p' | sed 's/#.*//')"
if [ -z "$fw_url" ] || [ -z "$fw_sha256" ]; then
	echo "---- no firmware URL/SHA256 in manifest ----" >> /tmp/webs_upgrade.log
	finish_error 3
fi

if [ "$cfg_trigger" = "1" ]; then
	nvram set cfg_fwstatus=6
fi

echo "---- wget fw $fw_url ----" >> /tmp/webs_upgrade.log
/usr/sbin/wget $wget_options "$fw_url" -O "$firmware_path"
if [ "$?" != "0" ]; then
	echo "---- download fw failed ----" >> /tmp/webs_upgrade.log
	finish_error 1
fi

got_sha256="$(/usr/sbin/openssl dgst -sha256 "$firmware_path" | awk '{print $2}')"
if [ "$got_sha256" != "$fw_sha256" ]; then
	echo "---- fw sha256 mismatch ----" >> /tmp/webs_upgrade.log
	finish_error 3
fi

nvram set firmware_check=0
firmware_check "$firmware_path"
sleep 1
if [ "$(nvram get firmware_check)" != "1" ]; then
	echo "---- fw check failed ----" >> /tmp/webs_upgrade.log
	finish_error 3
fi

echo "---- fw check OK ----" >> /tmp/webs_upgrade.log
rm -f /tmp/wlan_update.txt /tmp/wlan_update.sig
nvram set webs_state_upgrade=2
nvram set fwpath=2
rc rc_service stop_logger
rc rc_service "stop_jffs2 0"
sleep 1
if [ "$cfg_trigger" != "1" ]; then
	nvram commit
	rc rc_service restart_upgrade
fi
nvram set webs_state_upgrade=1
nvram commit
