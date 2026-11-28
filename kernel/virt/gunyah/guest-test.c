/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "gunyah-guest"
#include"gunyah-private.h"
#include<kernel/virt/vm.h>
#include<kernel/core/cmdline.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include<kernel/task/task-api.h>
#include<aux/virt-guest.h>
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>

extern char gunyah_guest_start[],gunyah_guest_end[];
static bool requested;
REGISTER_CMDLINE(gunyah_guest_test){
	.key="gunyah_guest_test",.type=cmd_cb_bool,.target.boolean=&requested,.val_len=sizeof(requested),
};

int gh_guest_diagnostic(void){
	if(!requested)return ENODEV;
	virt_vm*vm=virt_vm_create(VIRT_ENGINE_AUTO,40);
	if(!vm)return errno?:ENODEV;
	virt_engine_info info={0};
	if(!virt_vm_get_info(vm,&info))log_info("Gunyah guest qualification engine=%u caps=0x%x source/runtime firmware required",
		(unsigned)info.kind,info.capabilities);
	virt_vcpu*cpu=NULL;
	void*tree=NULL;
	int result=virt_vm_capability(vm,VIRT_CAP_IMAGE_BOOT|VIRT_CAP_MMIO_COMPLETION|VIRT_CAP_MEMORY_SHARE|VIRT_CAP_DOORBELL);
	if(result)goto done;
	result=virt_vm_alloc_memory(vm,AUX_VIRT_TINY_MEMORY);
	if(result)goto done;
	tree=malloc(AUX_VIRT_TINY_DTB_SIZE);
	if(!tree){result=ENOMEM;goto done;}
	result=aux_virt_guest_fdt(tree,AUX_VIRT_TINY_DTB_SIZE,AUX_VIRT_TINY_BASE,AUX_VIRT_TINY_MEMORY,1);
	if(!result)result=virt_vm_copy_memory(vm,0,gunyah_guest_start,gunyah_guest_end-gunyah_guest_start,true);
	if(!result)result=virt_vm_copy_memory(vm,AUX_VIRT_TINY_DTB_OFFSET,tree,AUX_VIRT_TINY_DTB_SIZE,true);
	if(result)goto done;
	cpu=virt_vcpu_create(vm,0);
	if(!cpu){result=errno?:ENOMEM;goto done;}
	virt_boot boot={.address=AUX_VIRT_TINY_BASE,.entry=AUX_VIRT_TINY_BASE,
		.dtb_offset=AUX_VIRT_TINY_DTB_OFFSET,.dtb_size=AUX_VIRT_TINY_DTB_SIZE};
	result=virt_vm_boot(vm,&boot);
	if(result)goto done;
	char output[64]={0};
	unsigned bytes=0,bells=0;
	bool shutdown=false;
	uint64_t start=timer_read_milliseconds();
	while(timer_read_milliseconds()-start<5000){
		virt_exit exit={0};
		result=virt_vcpu_run(cpu,0,&exit);
		if(result)break;
		if(exit.reason==VIRT_EXIT_SHUTDOWN){shutdown=true;break;}
		if(exit.reason==VIRT_EXIT_MMIO_DATA){
			if(!exit.mmio.write){result=EPROTO;break;}
			if(exit.mmio.address==0x9000000&&exit.mmio.size==1&&bytes<sizeof(output)-1)output[bytes++]=exit.mmio.data;
			else if(exit.mmio.address==0x9000008&&exit.mmio.size==4&&exit.mmio.data==1){
				result=virt_vm_doorbell(vm,1,1);
				if(result)break;
				bells++;
			}else{result=EPROTO;break;}
			result=virt_vcpu_complete_mmio(cpu,0,false);
			if(result)break;
		}else if(exit.reason!=VIRT_EXIT_INTERRUPT&&exit.reason!=VIRT_EXIT_WFI){result=EPROTO;break;}
		task_yield();
	}
	if(!result&&(!shutdown||strcmp(output,"GUNYAH_GUEST_HELLO\n")||bells!=1))result=EIO;
	if(!result){
		log_info("GUNYAH_GUEST_HELLO; MMIO complete, doorbell acknowledged");
		result=virt_vm_stop(vm);
	}
	if(!result)result=virt_vm_reset(vm);
	if(!result)result=virt_vm_reclaim_memory(vm);
	if(!result)result=virt_vm_shutdown(vm);
	if(!result)log_info("guest stopped/reset; memory reclaimed, SCM restored, VM deallocated, dedicated memory freed");
done:
	free(tree);
	virt_vcpu_unref(cpu);
	virt_vm_unref(vm);
	return result;
}

REGISTER_DRIVER_SELFTEST(gunyah_guest,"gunyah-guest","Gunyah guest MMIO and reclaimed dedicated memory",gh_guest_diagnostic,SELFTEST_ALLOW_ENODEV|SELFTEST_ALLOW_ENOTSUP);
