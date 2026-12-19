// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include"standby.h"

void standby_screen(standby_policy*policy,bool off,uint64_t now){
	if(policy->off==off)return;
	policy->off=off;
	policy->off_since=now;
}

static size_t exempt_index(const standby_policy*policy,uid_t uid){
	for(size_t i=0;i<policy->count;i++)
		if(policy->exempt[i]==uid)return i;
	return policy->count;
}

int standby_exempt(standby_policy*policy,uid_t uid,bool exempt){
	size_t index=exempt_index(policy,uid);
	if(!exempt){
		if(index<policy->count)policy->exempt[index]=policy->exempt[--policy->count];
		return 0;
	}
	if(index<policy->count)return 0;
	if(index==STANDBY_EXEMPT_MAX)return -ENOSPC;
	policy->exempt[policy->count++]=uid;
	return 0;
}

int standby_delay(const standby_policy*policy,uid_t uid,uint64_t now){
	uint64_t elapsed,phase;
	if(!policy->off||exempt_index(policy,uid)<policy->count)return 0;
	elapsed=now>=policy->off_since?now-policy->off_since:0;
	if(elapsed<STANDBY_INTERVAL_MS)return STANDBY_INTERVAL_MS-(int)elapsed;
	phase=elapsed%STANDBY_INTERVAL_MS;
	return phase<STANDBY_WINDOW_MS?0:STANDBY_INTERVAL_MS-(int)phase;
}
