/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>
#include"../nettools.h"
#include"netd.h"

static int prepare_dir(const char*path,mode_t mode,uid_t uid,gid_t gid){
	int fd,r=0;
	if(mkdir(path,mode)<0&&errno!=EEXIST)return errno;
	fd=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return errno;
	if(fchown(fd,uid,gid)<0||fchmod(fd,mode)<0)r=errno;
	{int saved=errno;close(fd);errno=saved;}
	return r;
}

/*
 * netd owns the state directory and hands only the DHCP tree to its
 * unprivileged unit. The daemon validates that tree; it never chowns it.
 */
int netd_prepare_state(void){
	static const char*const dhcp_dirs[]={
		NETD_STATE_PATH "/dhcp",
		NETD_STATE_PATH "/dhcp/clients",
	};
	int r;
	if((r=prepare_dir(NETD_STATE_PATH,0711,0,0)))return r;
	for(size_t i=0;i<ARRAY_SIZE(dhcp_dirs);i++)
		if((r=prepare_dir(dhcp_dirs[i],0700,NETD_DHCP_UID,
		   NETD_DHCP_GID)))return r;
	return 0;
}
