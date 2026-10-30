/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<string.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<unistd.h>
#include"dhcpd.h"

int dhcpd_drop_privileges(void){
	struct __user_cap_header_struct header={
		.version=_LINUX_CAPABILITY_VERSION_3,
		.pid=0,
	};
	struct __user_cap_data_struct caps[2]={{0}};
	if(setgroups(0,NULL)<0)return errno;
	if(setgid(NETD_DHCP_GID)<0)return errno;
	// keep permitted capabilities across the id change, then narrow them
	if(prctl(PR_SET_KEEPCAPS,1,0,0,0)<0)return errno;
	if(setuid(NETD_DHCP_UID)<0)return errno;
	if(prctl(PR_SET_KEEPCAPS,0,0,0,0)<0)return errno;
	caps[0].permitted=1U<<CAP_NET_RAW;
	caps[0].effective=caps[0].permitted;
	if(capset(&header,caps)<0)return errno;
	memset(caps,0,sizeof(caps));
	if(capget(&header,caps)<0)return errno;
	if(caps[0].permitted!=(1U<<CAP_NET_RAW)||
	   caps[0].effective!=(1U<<CAP_NET_RAW)||
	   caps[0].inheritable||caps[1].permitted||caps[1].effective)
		return EPERM;
	return 0;
}
