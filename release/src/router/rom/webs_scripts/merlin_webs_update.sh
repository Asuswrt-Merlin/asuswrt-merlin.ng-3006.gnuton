#!/bin/sh

# Please increment whenever updater behavior or feed compatibility changes.
# SCRIPT_VERSTAG format: YYMMDDHH
readonly SCRIPT_VERSTAG="26121512"

wget_options="-q -t 2 -T 30"

fwsite="https://raw.githubusercontent.com/Asuswrt-Merlin/asuswrt-merlin.ng-3006.gnuton/master/updates"

nvram set webs_state_update=0 # INITIALIZING
nvram set webs_state_flag=0   # 0: Don't do upgrade  1: Do upgrade
nvram set webs_state_error=0
nvram set webs_state_url=""

#openssl support rsa check
IS_SUPPORT_NOTIFICATION_CENTER=$(nvram get rc_support|grep -i nt_center)
if [ "$IS_SUPPORT_NOTIFICATION_CENTER" != "" ]; then
. /tmp/nc/event.conf
fi
# current firmware information
current_base=$(nvram get firmver | sed "s/\.//g")
current_firm=$(nvram get buildno | cut -d. -f1)
current_buildno=$(nvram get buildno | cut -d. -f2)
current_extendno="$(nvram get extendno | awk -F'[_-]' '{print $1}')"
current_gnuton="$(nvram get extendno | sed -n 's/.*gnuton\([0-9]\+\).*/\1/p')"
[ -z "$current_gnuton" ] && current_gnuton=0
echo "$(nvram get extendno)" | grep -qiE 'beta|alpha' && current_is_beta=1 || current_is_beta=0

# get firmware information
forsq=$(nvram get apps_sq)
productid=$(nvram get productid)
model="$productid#"
variant="default"
echo "$(nvram get rc_support)" | grep -qw rog && variant="rog"

# This repo has no separate test feed: use the main 3006 feed for both paths.
if [ "$forsq" == "1" ]; then
	echo "---- update sq normal (main feed)----" > /tmp/webs_upgrade.log
else
	echo "---- update real normal----" > /tmp/webs_upgrade.log
fi
/usr/sbin/wget $wget_options $fwsite/manifest_3006.txt -O /tmp/wlan_update.txt
download_ret=$?
if [ "$download_ret" = "0" ]; then
	/usr/sbin/wget $wget_options $fwsite/manifest_3006.txt.sig -O /tmp/wlan_update.sig
	download_ret=$?
fi

if [ "$download_ret" != "0" ]; then
	echo "---- download manifest/signature failed ----" >> /tmp/webs_upgrade.log
	nvram set webs_state_error=1
	rm -f /tmp/wlan_update.*
elif ! /usr/sbin/openssl dgst -sha256 -verify /usr/sbin/merlin_update.pem -signature /tmp/wlan_update.sig /tmp/wlan_update.txt >/dev/null 2>&1; then
	echo "---- manifest signature check failed ----" >> /tmp/webs_upgrade.log
	nvram set webs_state_error=3
	rm -f /tmp/wlan_update.*
else
	update_line="$(grep "^${model}" /tmp/wlan_update.txt | grep "#VAR${variant}#" | tail -n1)"
	if [ -z "$update_line" ]; then
		update_line="$(grep "^${model}" /tmp/wlan_update.txt | grep -v "#VAR" | tail -n1)"
	fi

	fullver="$(echo "$update_line" | sed 's/.*#FW//')"
	fullver=$(echo $fullver | sed s/#.*//;)
	firmbase=$(echo $fullver | cut -d. -f1)
	firmver=$(echo $fullver | cut -d. -f2)
	buildno=$(echo $fullver | cut -d. -f3)

	extendno="$(echo "$update_line" | sed 's/.*#EXT//')"
	extendno=$(echo $extendno | sed s/#.*//;)
	lextendno=$(echo $extendno | sed s/-g.*//;)

	new_gnuton="$(echo $extendno | sed -n 's/.*gnuton\([0-9]\+\).*/\1/p')"
	[ -z "$new_gnuton" ] && new_gnuton=0
	echo "$extendno" | grep -qiE 'beta|alpha' && new_is_beta=1 || new_is_beta=0

	nvram set webs_state_info=${firmbase}_${firmver}_${buildno}_${extendno}

	rm -f /tmp/wlan_update.*
fi

echo "---- Have ${current_base}.${current_firm}.${current_buildno}_${current_extendno}----" >> /tmp/webs_upgrade.log
echo "---- Stable available ${firmbase}.${firmver}.${buildno}_${extendno}----" >> /tmp/webs_upgrade.log

update_webs_state_info=$(nvram get webs_state_info)
last_webs_state_info=$(nvram get webs_last_info)
if [ "$firmbase" == "" ] || [ "$firmver" == "" ] || [ "$buildno" == "" ] || [ "$lextendno" == "" ]; then
	[ "$(nvram get webs_state_error)" = "0" ] && nvram set webs_state_error=1	# exist no Info
else

	if [ "$current_base" -lt "$firmbase" ]; then
	        newfirm=1
	elif [ "$current_base" -eq "$firmbase" ] && [ "$current_firm" -lt "$firmver" ]; then
	        newfirm=1
	elif [ "$current_base" -eq "$firmbase" ] && [ "$current_firm" -eq "$firmver" ] && [ "$current_buildno" -lt "$buildno" ]; then
	        newfirm=1
	elif [ "$current_base" -eq "$firmbase" ] && [ "$current_firm" -eq "$firmver" ] && [ "$current_buildno" -eq "$buildno" ] && [ "$current_extendno" -lt "$lextendno" ]; then
		newfirm=1
	elif [ "$current_base" -eq "$firmbase" ] && [ "$current_firm" -eq "$firmver" ] && [ "$current_buildno" -eq "$buildno" ] && [ "$current_extendno" -eq "$lextendno" ] && [ "$current_gnuton" -lt "$new_gnuton" ]; then
		newfirm=1
	elif [ "$current_base" -eq "$firmbase" ] && [ "$current_firm" -eq "$firmver" ] && [ "$current_buildno" -eq "$buildno" ] && [ "$current_extendno" -eq "$lextendno" ] && [ "$current_gnuton" -eq "$new_gnuton" ] && [ "$current_is_beta" -eq 1 ] && [ "$new_is_beta" -eq 0 ]; then
		newfirm=1
	else
		newfirm=0
	fi

	if [ "$newfirm" -eq "1" ]; then
		echo "---- Update available" >> /tmp/webs_upgrade.log
		nvram set webs_state_flag=1	# Do upgrade
		if [ "$IS_SUPPORT_NOTIFICATION_CENTER" != "" ]; then
			if [ "$last_webs_state_info" != "$update_webs_state_info" ]; then
				Notify_Event2NC "$SYS_FW_NWE_VERSION_AVAILABLE_EVENT" "{\"fw_ver\":\"$update_webs_state_info\"}"
				nvram set webs_last_info="$update_webs_state_info"
			fi
		fi
	fi
fi
# download releasee note
webs_state_flag=$(nvram get webs_state_flag)

if [ "$webs_state_flag" -eq "1" ]; then
	# Release note files keep the tag spelling (3006_102.9_1-gnuton1_note.txt),
	# unlike webs_state_info which uses underscores between all version parts.
	releasenote_file0_US="${firmbase}_${firmver}.${buildno}_${extendno}_note.txt"
	releasenote_path0="/tmp/release_note0.txt"
	if [ "$forsq" == "1" ]; then
		echo "---- download SQ release note (main feed) $fwsite/$releasenote_file0_US ----" >> /tmp/webs_upgrade.log
	else
		echo "---- download real release note ----" >> /tmp/webs_upgrade.log
	fi
	/usr/sbin/wget $wget_options $fwsite/$releasenote_file0_US -O $releasenote_path0
	echo "---- $fwsite/$releasenote_file0_US ----" >> /tmp/webs_upgrade.log

	if [ "$?" != "0" ]; then
		echo "---- download SQ release note failed ----" >> /tmp/webs_upgrade.log
		nvram set webs_state_error=1
	fi
fi

nvram set webs_state_update=1
