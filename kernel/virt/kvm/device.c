/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kvm"
#include"kvm-private.h"
#include<kernel/fs/devtmpfs.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/soc/cpu.h>
#include<sys/stat.h>
#include<errno.h>
#include<string.h>

int kvm_capability(const virt_engine_info*info,uint64_t capability,intn_t*result){
	*result=0;
	if(!info)return 0;
	switch(capability){
		case KVM_CAP_USER_MEMORY:
		case KVM_CAP_ONE_REG:
		case KVM_CAP_SYNC_MMU:
		case KVM_CAP_READONLY_MEM:
		case KVM_CAP_MP_STATE:
		case KVM_CAP_ARM_PSCI:
		case KVM_CAP_ARM_PSCI_0_2:
		case KVM_CAP_SYSTEM_EVENT_DATA:
		case KVM_CAP_IMMEDIATE_EXIT: *result=1;break;
		case KVM_CAP_NR_MEMSLOTS: *result=VIRT_MEMORY_SLOT_COUNT;break;
		case KVM_CAP_MAX_VCPUS:
		case KVM_CAP_MAX_VCPU_ID: *result=info->max_vcpus;break;
		case KVM_CAP_NR_VCPUS:
			for(unsigned index=0;index<ARRAY_SIZE(cpus_virt_map);index++)
				if(cpus_virt_map[index]&&cpus_virt_map[index]->status==CPU_RUNNING)(*result)++;
			*result=MIN(*result,info->max_vcpus);
			break;
		case KVM_CAP_ARM_VM_IPA_SIZE: *result=info->max_ipa_bits;break;
		case KVM_CAP_ARM_USER_IRQ:
		case KVM_CAP_ARM_IRQ_LINE_LAYOUT_2:*result=!!(info->features&VIRT_ENGINE_CPU_IRQ_LINES);break;
		case KVM_CAP_IRQCHIP:
		case KVM_CAP_DEVICE_CTRL:*result=!!(info->features&VIRT_ENGINE_CPU_IRQ_LINES);break;
		default:break;
	}
	return 0;
}

static int device_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result){
	(void)fo;
	switch(action){
		case KVM_GET_API_VERSION:
			if(value)return EINVAL;
			*result=KVM_API_VERSION;return 0;
		case KVM_GET_VCPU_MMAP_SIZE:
			if(value)return EINVAL;
			*result=PAGE_SIZE;return 0;
		case KVM_CREATE_VM: return kvm_create_vm(mm,value,result);
		case KVM_CHECK_EXTENSION:{
			virt_engine_info info;
			if(virt_engine_query(arm64_native_engine_kind(),&info))return kvm_capability(NULL,value,result);
			return kvm_capability(&info,value,result);
		}
		default:return EINVAL;
	}
}

static const file_operations device_ops={.ioctl=device_ioctl,.map_user=kvm_no_map};

static void register_kvm(void){
	int result=devfs_register("kvm",FILE_CHAR,makedev(10,232),0660,&device_ops,NULL);
	if(result)log_warn("register device failed: %s",strerror(result));
}

KERNEL_CONSTRUCTOR(register_kvm);
