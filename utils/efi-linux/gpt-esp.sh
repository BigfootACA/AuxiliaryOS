#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later

make_gpt_esp(){
	local disk=$1 mib=$2 uuid=$3 tree=$4
	local start=2048 sectors=$((mib*2048))
	(umask 077; set -o noclobber; : > "$disk") || return
	truncate -s "$(((start+sectors+2048)*512))" "$disk" || return
	{
		printf 'label: gpt\nunit: sectors\n\n'
		printf 'start=%s, size=%s, type=c12a7328-f81f-11d2-ba4b-00a0c93ec93b, uuid=%s\n' "$start" "$sectors" "$uuid"
	} | sfdisk --quiet --no-reread --no-tell-kernel "$disk" || return
	local image="$disk@@$((start*512))"
	mformat -i "$image" -F -T "$sectors" -v EFIBOOT :: || return
	mcopy -i "$image" -s "$tree"/* ::/
}
