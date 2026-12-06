/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/auxv.h>
#include <sys/prctl.h>
#include <syscall.h>
#include <linux/lsm.h>
#include <dlfcn.h>

int main(int argc,char **argv)
{
	if(argc!=4)return 2;
	bool secure=atoi(argv[1]),transition=atoi(argv[2]);
	const char *domain=argv[3];
	bool valid=getauxval(AT_SECURE)==(unsigned)secure&&getuid()==0&&geteuid()==0&&
		getgid()==0&&getegid()==0;
	uint64_t storage[40]={0};
	struct lsm_ctx *context=(void*)storage;
	uint32_t size=sizeof(storage);
	context->id=0x4155585445ULL;
	valid&=syscall(SYS_lsm_get_self_attr,LSM_ATTR_CURRENT,context,&size,LSM_FLAG_SINGLE,0,0)==1&&
		context->ctx_len==strlen(domain)+1&&!memcmp(context->ctx,domain,context->ctx_len);
	valid&=prctl(PR_GET_DUMPABLE,0UL,0UL,0UL,0UL)==(transition?0:1);
	const char *path=getenv("LD_LIBRARY_PATH"),*home=getenv("HOME");
	valid&=secure?!path:path&&!strcmp(path,"/tmp/mac-home/.local/lib");
	valid&=home&&!strcmp(home,"/tmp/mac-home");
	void *plugin=dlopen("libdlopen-user.so",RTLD_NOW|RTLD_LOCAL);
	valid&=secure?!plugin:plugin!=NULL;
	if(plugin)dlclose(plugin);
	printf("MAC exec probe: secure=%lu dumpable=%d unsafe_env=%u home_library=%u %s\n",
		getauxval(AT_SECURE),prctl(PR_GET_DUMPABLE,0UL,0UL,0UL,0UL),path!=NULL,plugin!=NULL,valid?"PASS":"FAIL");
	return valid?0:1;
}
