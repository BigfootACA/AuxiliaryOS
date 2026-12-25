#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Print one makefile holding every compiler depfile under O. Make copies
# MAKEFILE_LIST for each makefile it reads, so reading thousands takes minutes.
set -eu

O=$1
out=$O/.deps.mk
tmp=$(mktemp "$out.XXXXXX")
trap 'rm -f "$tmp" "$tmp.list"' EXIT
trap 'exit 1' HUP INT TERM

# no pipe from find: its failure has to fail the merge
find "$O" -type f -name '*.d' -printf '%p %i %s %T@ %C@\n' >"$tmp.list"
key=$({ cat "$0";LC_ALL=C sort "$tmp.list"; } | sha256sum)
key="# ${key%% *}"
if [ -f "$out" ]&&[ "$(head -n 1 "$out")" = "$key" ];then
	printf '%s\n' "$out"
	exit 0
fi

# join continued rules and name each -MP empty rule once
printf '%s\n' "$key" >"$tmp"
find "$O" -type f -name '*.d' ! -name '*.a.d' -print0 >"$tmp.list"
xargs -0 -r <"$tmp.list" awk '
	function end(){
		if(line~/:$/&&line!~/[ \t]/)empty[substr(line,1,length(line)-1)]=1
		else if(line!="")print line
		line=""
	}
	FNR==1{end()}
	sub(/\\$/," "){line=line $0;next}
	{line=line $0;end()}
	END{
		end()
		for(name in empty){
			list=list name " "
			if(++n%100==0){print list ":";list=""}
		}
		if(list!="")print list ":"
	}
' >>"$tmp"
chmod 644 "$tmp"
mv -f "$tmp" "$out"
printf '%s\n' "$out"
