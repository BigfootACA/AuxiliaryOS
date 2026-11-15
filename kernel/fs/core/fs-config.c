/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<fnmatch.h>
#include<stdint.h>
#include<kernel/fs/fs-config.h>

typedef struct fs_config_rule{
	const char*path;
	uint32_t uid,gid,mode;
}fs_config_rule;

static const fs_config_rule rules[]={
#include<generated/fs-config.h>
};

void fs_config_apply(const char*path,uid_t*uid,gid_t*gid,mode_t*mode){
	for(size_t index=0;index<sizeof(rules)/sizeof(rules[0]);index++){
		const fs_config_rule*rule=&rules[index];
		if(fnmatch(rule->path,path,0))continue;
		if(uid&&rule->uid!=UINT32_MAX)*uid=rule->uid;
		if(gid&&rule->gid!=UINT32_MAX)*gid=rule->gid;
		if(mode&&rule->mode!=UINT32_MAX)*mode=(*mode&~07777U)|rule->mode;
	}
}
