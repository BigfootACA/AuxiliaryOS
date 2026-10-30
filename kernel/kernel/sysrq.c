/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/reboot.h>
#include<kernel/core/sysrq.h>

static kern_sysrq_test_fn test_fn;
static void*test_priv;

void kern_sysrq_test_override(kern_sysrq_test_fn fn,void*priv){
	test_fn=fn;
	test_priv=priv;
}

int kern_sysrq_validate(char key){
	return key=='b'||key=='c'?0:EOPNOTSUPP;
}

int kern_sysrq_invoke(char key){
	int r=kern_sysrq_validate(key);
	if(r)return r;
	if(test_fn)return test_fn(key,test_priv);
	if(key=='b'){
		log_emerg("sysrq: resetting");
		return kern_reboot(REBOOT_REBOOT_WARM);
	}
	log_emerg("sysrq: trigger a crash");
	panic("sysrq triggered crash");
}

int kern_sysrq_proc_write(const void*data,size_t count,size_t*done){
	const char*keys=data;
	bool bulk=false;
	if(!done||(!data&&count))return EINVAL;
	*done=0;
	for(size_t i=0;i<count;i++){
		if(keys[i]=='_')bulk=true;
		else (void)kern_sysrq_invoke(keys[i]);
		if(!bulk)break;
	}
	*done=count;
	return 0;
}
