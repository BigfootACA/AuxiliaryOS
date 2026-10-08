/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<stdbool.h>
#include<stdint.h>
#include<errno.h>
#include<syscall.h>
#include<kernel/task/syscall.h>

bool ktest_tls_schedule_preserves_errno(void){
	int*slot=__errno_location();
	if(!slot)return false;
	int saved=*slot;
	*slot=EIO;
	for(unsigned i=0;i<64;i++)if(syscall(SYS_sched_yield,0,0,0,0,0,0))return false;
	bool result=slot==__errno_location()&&errno==EIO;
	*slot=saved;
	return result;
}
