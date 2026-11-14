/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<linux/sync_file.h>
#include<poll.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<sys/ioctl.h>
#include<sys/wait.h>
#include<unistd.h>

_Static_assert(sizeof(struct sync_merge_data)==48,"merge ABI");
_Static_assert(sizeof(struct sync_fence_info)==80,"fence ABI");
_Static_assert(sizeof(struct sync_file_info)==56,"info ABI");
_Static_assert(sizeof(struct sync_set_deadline)==16,"deadline ABI");

static unsigned passed,failed;
#define check(c,s) do{if(c)passed++;else{failed++;dprintf(2,"FAIL: Linux sync_file: %s (errno=%d)\n",s,errno);}}while(0)

int main(void){
	/* The kernel fixture supplies completed success/error fences as fd 0/1. */
	struct pollfd p[2]={{.fd=0,.events=POLLIN},{.fd=1,.events=POLLIN}};
	check(poll(p,2,0)==2&&p[0].revents==POLLIN&&p[1].revents==POLLIN,"poll completed descriptors");
	struct sync_file_info info={0};
	check(!ioctl(0,SYNC_IOC_FILE_INFO,&info)&&info.status==1&&info.num_fences==1,"query success");
	struct sync_fence_info detail={0};
	info=(struct sync_file_info){.num_fences=1,.sync_fence_info=(uintptr_t)&detail};
	check(!ioctl(1,SYNC_IOC_FILE_INFO,&info)&&info.status==-EIO&&detail.status==-EIO&&
		detail.timestamp_ns&&!detail.flags&&!strcmp(detail.driver_name,"sync-test"),"error and timestamp ABI");
	info=(struct sync_file_info){.flags=1};
	check(ioctl(0,SYNC_IOC_FILE_INFO,&info)==-1&&errno==EINVAL,"reject flags");
	info=(struct sync_file_info){.num_fences=1,.sync_fence_info=UINT64_MAX};
	check(ioctl(0,SYNC_IOC_FILE_INFO,&info)==-1&&errno==EFAULT,"reject nested pointer");
	check(ioctl(0,SYNC_IOC_FILE_INFO,(void*)1)==-1&&errno==EFAULT,"reject argument pointer");
	struct sync_set_deadline deadline={.deadline_ns=1};
	check(!ioctl(0,SYNC_IOC_SET_DEADLINE,&deadline),"deadline is a hint on completed fence");
	deadline.pad=1;
	check(ioctl(0,SYNC_IOC_SET_DEADLINE,&deadline)==-1&&errno==EINVAL,"reject deadline padding");
	struct sync_merge_data merge={.fd2=1};
	memset(merge.name,'m',sizeof(merge.name));
	check(!ioctl(0,SYNC_IOC_MERGE,&merge),"merge completed fences");
	int merged=merge.fence;
	check(merged>=3&&(fcntl(merged,F_GETFD)&FD_CLOEXEC),"merged fd is close-on-exec");
	info=(struct sync_file_info){0};
	check(!ioctl(merged,SYNC_IOC_FILE_INFO,&info)&&info.status==-EIO&&
		info.num_fences==2&&info.name[31]==0,
		"completed merge preserves success and error children");
	int duplicate=dup(merged);
	close(merged);
	pid_t child=fork();
	if(!child){
		struct sync_file_info inherited={0};
		_exit(ioctl(duplicate,SYNC_IOC_FILE_INFO,&inherited)||
			inherited.status!=-EIO);
	}
	int status=-1;
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"dup and fork retain the shared open description");
	close(duplicate);
	merge=(struct sync_merge_data){.fd2=2};
	check(ioctl(0,SYNC_IOC_MERGE,&merge)==-1&&errno==ENOENT,"reject non-sync_file descriptor");
	merge.fd2=-1;
	check(ioctl(0,SYNC_IOC_MERGE,&merge)==-1&&errno==ENOENT,"reject invalid descriptor");
	merge.flags=1;
	check(ioctl(0,SYNC_IOC_MERGE,&merge)==-1&&errno==EINVAL,"reject merge flags");
	dprintf(2,"Linux sync_file probe: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
