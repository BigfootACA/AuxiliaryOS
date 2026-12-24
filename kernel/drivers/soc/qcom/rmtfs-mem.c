/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Qualcomm remote-filesystem shared memory, adapted from Linux rmtfs_mem.c.
 */

#define TAG "qcom-rmtfs-mem"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/qcom/scm.h>
#include<platform.h>
#include"rmtfs-mem.h"

#define RMTFS_CHAR_MAJOR 241U
#define RMTFS_MAX_MINOR  0xfffffU
#define RMTFS_MAX_VMIDS  2U
#define RMTFS_MAX_PERMS  (RMTFS_MAX_VMIDS+1U)

static int rmtfs_open(file*fo,void*data){
	qcom_rmtfs_mem*mem=data;
	uintn_t flags;
	int r=0;
	if(unlikely(!fo||!mem))return EINVAL;
	flags=spinlock_lock_irqsave(&mem->lock);
	if(unlikely(!mem->ready||mem->removing||!mem->base))r=ENODEV;
	else if(unlikely(mem->users==UINT_MAX))r=EOVERFLOW;
	else mem->users++;
	spinlock_unlock_irqrestore(&mem->lock,flags);
	if(r)return r;
	fo->private=mem;
	return 0;
}

static int rmtfs_close(file*fo){
	qcom_rmtfs_mem*mem;
	uintn_t flags;
	if(!fo)return 0;
	mem=fo->private;
	if(!mem)return 0;
	flags=spinlock_lock_irqsave(&mem->lock);
	if(unlikely(!mem->users))WARN_ON(true);
	else mem->users--;
	spinlock_unlock_irqrestore(&mem->lock,flags);
	fo->private=NULL;
	return 0;
}

static int rmtfs_transfer(
	file*fo,mm_struct*mm,uintn_t user,void*kernel,size_t length,size_t*done,
	bool write,off_t*pos
){
	qcom_rmtfs_mem*mem;
	size_t offset;
	size_t count;
	uintn_t flags;
	int r;
	if(unlikely(!fo||!done||(!mm&&!kernel)))return EINVAL;
	mem=fo->private;
	if(unlikely(!mem))return EBADF;
	if(unlikely(mm&&!user))return EFAULT;
	*done=0;
	if((r=mutex_lock(&fo->pos_lock))!=0)return r;
	flags=spinlock_lock_irqsave(&mem->lock);
	if(!mem->ready||mem->removing||!mem->base)r=ENODEV;
	else r=0;
	spinlock_unlock_irqrestore(&mem->lock,flags);
	if(r)goto out;
	off_t start=file_io_offset(fo,pos);
	if(unlikely(start<0)){
		r=EINVAL;
		goto out;
	}
	offset=(size_t)start;
	if(offset>=mem->size){
		r=0;
		goto out;
	}
	count=MIN(length,mem->size-offset);
	mem_barrier();
	if(mm){
		if(write)r=mm_copy_from_user(mm,(uint8_t*)mem->base+offset,user,count);
		else r=mm_copy_to_user(mm,user,(uint8_t*)mem->base+offset,count);
	}else{
		if(write)memcpy((uint8_t*)mem->base+offset,kernel,count);
		else memcpy(kernel,(uint8_t*)mem->base+offset,count);
		r=0;
	}
	if(r){
		r=EFAULT;
		goto out;
	}
	if(write)mem_barrier();
	file_io_advance(fo,pos,count);
	*done=count;
out:
	mutex_unlock(&fo->pos_lock);
	return r;
}

static int rmtfs_read(
	file*fo,void*buffer,size_t length,size_t*done,off_t*pos
){
	return rmtfs_transfer(fo,NULL,0,buffer,length,done,false,pos);
}

static int rmtfs_write(
	file*fo,const void*buffer,size_t length,size_t*done,off_t*pos
){
	return rmtfs_transfer(fo,NULL,0,(void*)buffer,length,done,true,pos);
}

static int rmtfs_read_user(file*fo,mm_struct*mm,uintn_t buffer,size_t length,size_t*done){
	return rmtfs_transfer(fo,mm,buffer,NULL,length,done,false,NULL);
}

static int rmtfs_write_user(file*fo,mm_struct*mm,uintn_t buffer,size_t length,size_t*done){
	return rmtfs_transfer(fo,mm,buffer,NULL,length,done,true,NULL);
}

static int rmtfs_set_pos(file*fo,off_t position){
	qcom_rmtfs_mem*mem;
	int r;
	if(unlikely(!fo||!fo->private))return EBADF;
	mem=fo->private;
	if((r=mutex_lock(&fo->pos_lock))!=0)return r;
	if(unlikely(position<0||(uint64_t)position>mem->size))r=EINVAL;
	else{
		fo->pos=position;
		r=0;
	}
	mutex_unlock(&fo->pos_lock);
	return r;
}

static int rmtfs_get_pos(file*fo,off_t*position){
	int r;
	if(unlikely(!fo||!fo->private||!position))return EBADF;
	if((r=mutex_lock(&fo->pos_lock))!=0)return r;
	*position=fo->pos;
	mutex_unlock(&fo->pos_lock);
	return 0;
}

static int rmtfs_get_size(file*fo,size_t*size){
	qcom_rmtfs_mem*mem;
	if(unlikely(!fo||!fo->private||!size))return EBADF;
	mem=fo->private;
	*size=mem->size;
	return 0;
}

static int rmtfs_map(file*fo,uintptr_t*address,off_t offset,size_t length,file_flag flag){
	qcom_rmtfs_mem*mem;
	uintn_t state_flags;
	int r=0;
	if(unlikely(!fo||!fo->private||!address))return EBADF;
	if(unlikely(flag!=FILE_READ&&flag!=FILE_WRITE))return EINVAL;
	mem=fo->private;
	state_flags=spinlock_lock_irqsave(&mem->lock);
	if(unlikely(!mem->ready||mem->removing||!mem->base))r=ENODEV;
	else if(unlikely(offset<0||(size_t)offset>mem->size||length>mem->size-(size_t)offset))r=EINVAL;
	else *address=(uintptr_t)mem->base+(size_t)offset;
	spinlock_unlock_irqrestore(&mem->lock,state_flags);
	return r;
}

static const file_operations rmtfs_fops={
	.open=rmtfs_open,
	.close=rmtfs_close,
	.read=rmtfs_read,
	.write=rmtfs_write,
	.read_user=rmtfs_read_user,
	.write_user=rmtfs_write_user,
	.map=rmtfs_map,
	.positional_io=true,
	.set_pos=rmtfs_set_pos,
	.get_pos=rmtfs_get_pos,
	.get_size=rmtfs_get_size,
	.map_uncached=true,
};

static int rmtfs_read_bool(of_node*node,const char*name,bool*value){
	fdt tree;
	const void*property;
	int length=0;
	if(unlikely(!node||!name||!value))return EINVAL;
	if(unlikely(!(tree=of_node_get_fdt(node))))return EINVAL;
	*value=false;
	property=fdt_getprop(tree,node->node,name,&length);
	if(!property){
		if(length==-FDT_ERR_NOTFOUND)return 0;
		return EINVAL;
	}
	if(unlikely(length!=0))return EINVAL;
	*value=true;
	return 0;
}

static void rmtfs_unmap(qcom_rmtfs_mem*mem){
	if(!mem)return;
	if(mem->dma_cpu){
		dma_free_coherent(mem->dev,mem->dma_size,mem->dma_cpu,mem->dma_addr);
		mem->dma_cpu=NULL;
		mem->dma_addr=0;
		mem->dma_size=0;
		mem->base=NULL;
		return;
	}
	if(!mem->base)return;
	vfree(mem->base);
	mem->base=NULL;
}

bool rmtfs_lend(qcom_rmtfs_mem*mem,uint32_t node){
	if(mem->lent&&mem->lent_node!=node)return false;
	mem->lent_node=node;
	mem->lent=true;
	return true;
}

void rmtfs_lend_end(qcom_rmtfs_mem*mem,uint32_t node){
	if(mem->lent_node==node)mem->lent=false;
}

static bool rmtfs_shared(const qcom_rmtfs_mem*mem){
	return mem->assignment_active&&mem->ownership!=UINT64_C(1)<<QCOM_SCM_VMID_HLOS;
}

static int rmtfs_reclaim(qcom_rmtfs_mem*mem){
	static const qcom_scm_vmperm hlos={
		.vmid=QCOM_SCM_VMID_HLOS,
		.perm=QCOM_SCM_PERM_RW,
	};
	return rmtfs_shared(mem)?mem->assign(mem->physical,mem->size,&mem->ownership,&hlos,1):0;
}

static int rmtfs_handoff_prepare(device_handoff_participant*participant,void**prepared){
	*prepared=participant->context;
	return 0;
}

/*
 * The next system gets the buffer as ordinary memory, so the remote must not
 * own it any more. The remote processors went offline before the plan was made;
 * a modem that is still up would fault on its next access.
 */
static int rmtfs_handoff_drain(device_handoff_participant*participant,void*prepared){
	qcom_rmtfs_mem*mem=prepared;
	int r=rmtfs_service_hold(mem);
	(void)participant;
	return r?:rmtfs_reclaim(mem);
}

/* Without the assignment the service stays closed: the modem could not use the buffer. */
static void rmtfs_handoff_rollback(device_handoff_participant*participant,void*prepared){
	qcom_rmtfs_mem*mem=prepared;
	int r=0;
	(void)participant;
	if(mem->assignment_active&&!rmtfs_shared(mem))
		r=mem->assign(mem->physical,mem->size,&mem->ownership,mem->target,mem->target_count);
	if(r)dev_error(mem->dev,"failed to share the buffer again after a cancelled handoff: %s",strerror(r));
	else __atomic_store_n(&mem->ready,true,__ATOMIC_RELEASE);
}

static void rmtfs_handoff_release(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
}

static int rmtfs_handoff_stop(device_handoff_participant*participant,void*prepared){
	(void)participant;
	return rmtfs_shared(prepared)?EBUSY:0;
}

static bool rmtfs_handoff_owns_dma(device_handoff_participant*participant,void*prepared,device*owner){
	qcom_rmtfs_mem*mem=prepared?:participant->context;
	return mem->dma_cpu&&mem->dev==owner;
}

static const device_handoff_ops rmtfs_handoff_ops={
	.prepare=rmtfs_handoff_prepare,
	.drain=rmtfs_handoff_drain,
	.rollback=rmtfs_handoff_rollback,
	.release=rmtfs_handoff_release,
	.stop=rmtfs_handoff_stop,
	.owns_dma=rmtfs_handoff_owns_dma,
};

int rmtfs_handoff_register(qcom_rmtfs_mem*mem){
	if(!mem->dma_cpu)return 0;
	mem->handoff=(device_handoff_participant){.name=mem->dev->id,.ops=&rmtfs_handoff_ops,.context=mem};
	return device_handoff_register(&mem->handoff);
}

int rmtfs_handoff_unregister(qcom_rmtfs_mem*mem){
	return mem->handoff.registered?device_handoff_unregister(&mem->handoff):0;
}

static int rmtfs_failed_probe_cleanup(qcom_rmtfs_mem*mem){
	int r;
	if(unlikely(!mem))return EINVAL;
	rmtfs_service_unregister(mem);
	rmtfs_ipcbus_unregister(mem);
	if((r=rmtfs_handoff_unregister(mem))||(r=rmtfs_reclaim(mem)))return r;
	if(mem->registered){
		r=devfs_unregister(mem->name,FILE_CHAR,makedev(RMTFS_CHAR_MAJOR,mem->client_id));
		if(r&&r!=ENODEV)return r;
		mem->registered=false;
	}
	rmtfs_unmap(mem);
	mem->assignment_active=false;
	mem->ready=false;
	mem->removing=false;
	return 0;
}

static int rmtfs_probe(device*dev){
	qcom_rmtfs_mem*mem;
	memory_map_flags map_flags={
		.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED,
	};
	const void*vmid_property;
	fdt tree;
	uint64_t physical;
	uint64_t size;
	uint32_t client_id;
	uint32_t vmids[RMTFS_MAX_VMIDS];
	uintn_t state_flags;
	bool guard_pages=false;
	bool sharedmem_uio=false;
	int vmid_count;
	int vmid_length=0;
	int r;
	int cleanup;
	int written;
	if(unlikely(!dev||!dev->data))return EINVAL;
	mem=dev->data;
	if(mem->base||mem->registered||mem->assignment_active){
		if((r=rmtfs_failed_probe_cleanup(mem))!=0)return r;
	}
	memzero(mem,sizeof(*mem));
	spinlock_init(&mem->lock);
	mem->dev=dev;
	mem->assign=qcom_scm_assign_mem;
	if(unlikely(!(tree=of_node_get_fdt(&dev->of))))return ENODEV;
	sharedmem_uio=of_is_compatible(&dev->of,"qcom,sharedmem-uio");
	if(sharedmem_uio){
		const char*reg_name=of_property_string(&dev->of,"reg-names",0,NULL);
		if(!reg_name||strcmp(reg_name,"rmtfs"))return ENODEV;
	}
	if(unlikely(!of_get_reg(&dev->of,0,&physical,&size)||!size||of_get_reg(&dev->of,1,NULL,NULL)))
		e_dev_err(EINVAL,dev,"invalid remote-filesystem memory region");
	if(
		unlikely(
			physical>UINT64_MAX-(size-1U)||physical>UINTN_MAX||size>SIZE_MAX||size>INT64_MAX||
			(physical&(PAGE_SIZE-1U))||(size&(PAGE_SIZE-1U))
		)
	)e_dev_err(ERANGE,dev,"unaligned or unrepresentable memory region");
	if(unlikely(size-1U>UINTN_MAX-(uintn_t)physical))
		e_dev_err(ERANGE,dev,"memory region exceeds the architecture address range");
	if((r=rmtfs_read_bool(&dev->of,"qcom,use-guard-pages",&guard_pages))!=0)
		e_dev_err(r,dev,"invalid qcom,use-guard-pages property");
	if(!guard_pages&&sharedmem_uio){
		if((r=rmtfs_read_bool(&dev->of,"qcom,guard-memory",&guard_pages))!=0)
			e_dev_err(r,dev,"invalid qcom,guard-memory property");
	}
	if(guard_pages&&!(sharedmem_uio&&!physical)){
		if(unlikely(size<=2U*PAGE_SIZE))e_dev_err(ERANGE,dev,"memory region is too small for guard pages");
		physical+=PAGE_SIZE;
		size-=2U*PAGE_SIZE;
	}
	if((r=of_read_u32(&dev->of,"qcom,client-id",&client_id))!=0)
		e_dev_err(EINVAL,dev,"missing qcom,client-id property");
	if(unlikely(client_id>RMTFS_MAX_MINOR))e_dev_err(ERANGE,dev,"client id %u exceeds the device minor range",client_id);
	vmid_count=of_count_u32(&dev->of,"qcom,vmid");
	if(vmid_count==-FDT_ERR_NOTFOUND)vmid_count=0;
	else if(vmid_count<0)e_dev_err(EINVAL,dev,"invalid qcom,vmid property");
	else if(vmid_count==0){
		vmid_property=fdt_getprop(tree,dev->of.node,"qcom,vmid",&vmid_length);
		if(vmid_property||vmid_length!=-FDT_ERR_NOTFOUND)e_dev_err(EINVAL,dev,"qcom,vmid must not be empty");
	}else if(unlikely(vmid_count>(int)RMTFS_MAX_VMIDS))
		e_dev_err(E2BIG,dev,"qcom,vmid contains %d entries, maximum is %u",vmid_count,RMTFS_MAX_VMIDS);
	for(int i=0;i<vmid_count;i++){
		if((r=of_read_u32_index(&dev->of,"qcom,vmid",i,&vmids[i]))!=0)
			e_dev_err(EINVAL,dev,"failed to read qcom,vmid entry %d",i);
		if(unlikely(vmids[i]>=64U||vmids[i]==QCOM_SCM_VMID_HLOS))e_dev_err(ERANGE,dev,"invalid remote VMID %u",vmids[i]);
		for(int j=0;j<i;j++)if(unlikely(vmids[j]==vmids[i]))e_dev_err(EINVAL,dev,"duplicate remote VMID %u",vmids[i]);
	}
	if(!vmid_count&&sharedmem_uio){
		vmids[0]=QCOM_SCM_VMID_MSS_MSA;
		vmid_count=1;
	}
	if(vmid_count&&unlikely(!qcom_scm_is_available()))return EPROBE_DEFER;
	if(sharedmem_uio&&!physical){
		size_t alloc_size=(size_t)size+(guard_pages?2U*PAGE_SIZE:0U);
		dma_addr_t dma_addr=0;
		void*cpu;
		(void)dma_set_mask_and_coherent(dev,UINT32_MAX);
		cpu=dma_alloc_coherent(dev,alloc_size,&dma_addr);
		if(!cpu)return ENOMEM;
		mem->dma_cpu=cpu;
		mem->dma_addr=dma_addr;
		mem->dma_size=alloc_size;
		physical=(uint64_t)dma_addr+(guard_pages?PAGE_SIZE:0U);
		mem->base=(uint8_t*)cpu+(guard_pages?PAGE_SIZE:0U);
	}
	mem->physical=physical;
	mem->size=(size_t)size;
	mem->client_id=client_id;
	mem->ownership=UINT64_C(1)<<QCOM_SCM_VMID_HLOS;
	mem->target[0]=(qcom_scm_vmperm){
		.vmid=QCOM_SCM_VMID_HLOS,
		.perm=QCOM_SCM_PERM_RW,
	};
	mem->target_count=1U+(unsigned)vmid_count;
	for(int i=0;i<vmid_count;i++){
		mem->target[i+1]=(qcom_scm_vmperm){
			.vmid=vmids[i],
			.perm=QCOM_SCM_PERM_RW,
		};
	}
	written=snprintf(mem->name,sizeof(mem->name),"qcom_rmtfs_mem%u",client_id);
	if(unlikely(written<=0||(size_t)written>=sizeof(mem->name))){
		r=EINVAL;
		goto fail;
	}
	if(!mem->base){
		mem->base=vmap_phys((uintn_t)physical,mem->size,MEM_KERNEL,map_flags);
		if(unlikely(!mem->base)){
			r=errno;
			if(!r)r=ENOMEM;
			return r;
		}
	}
	r=devfs_register(mem->name,FILE_CHAR,makedev(RMTFS_CHAR_MAJOR,client_id),S_IRUSR|S_IWUSR,&rmtfs_fops,mem);
	if(r)goto fail;
	mem->registered=true;
	if((r=rmtfs_handoff_register(mem)))goto fail;
	if(vmid_count){
		r=mem->assign(mem->physical,mem->size,&mem->ownership,mem->target,mem->target_count);
		if(r)goto fail;
		mem->assignment_active=true;
	}
	state_flags=spinlock_lock_irqsave(&mem->lock);
	mem->ready=true;
	spinlock_unlock_irqrestore(&mem->lock,state_flags);
	if((r=rmtfs_ipcbus_register(mem))){
		dev_warn(dev,"failed to publish remote-filesystem object: %s",
			strerror(r));
	}
	(void)rmtfs_service_register(mem);
	dev_info(
		dev,"remote-filesystem client %u memory 0x%"FMT_H64"-0x%"FMT_H64" exposed as /dev/%s%s",
		client_id,physical,physical+size-1U,mem->name,vmid_count?", SCM protected":""
	);
	return 0;
fail:
	cleanup=rmtfs_failed_probe_cleanup(mem);
	if(cleanup){
		dev_error(dev,"probe rollback failed after %s: %s",strerror(r),strerror(cleanup));
		return cleanup;
	}
	return r;
}

static int rmtfs_remove(device*dev){
	qcom_rmtfs_mem*mem;
	uint64_t hlos_mask=UINT64_C(1)<<QCOM_SCM_VMID_HLOS;
	uintn_t flags;
	bool was_ready;
	int r;
	int rollback;
	if(unlikely(!dev||!dev->data))return EINVAL;
	mem=dev->data;
	flags=spinlock_lock_irqsave(&mem->lock);
	was_ready=mem->ready;
	mem->removing=true;
	mem->ready=false;
	if(unlikely(mem->users)){
		mem->removing=false;
		mem->ready=was_ready;
		spinlock_unlock_irqrestore(&mem->lock,flags);
		return EBUSY;
	}
	spinlock_unlock_irqrestore(&mem->lock,flags);
	rmtfs_service_unregister(mem);
	rmtfs_ipcbus_unregister(mem);
	if((r=rmtfs_handoff_unregister(mem))||(r=rmtfs_reclaim(mem)))goto restore;
	if(mem->registered){
		r=devfs_unregister(mem->name,FILE_CHAR,makedev(RMTFS_CHAR_MAJOR,mem->client_id));
		if(r&&r!=ENODEV){
			if(mem->assignment_active&&mem->ownership==hlos_mask){
				rollback=mem->assign(mem->physical,mem->size,&mem->ownership,mem->target,mem->target_count);
				if(rollback){
					flags=spinlock_lock_irqsave(&mem->lock);
					mem->removing=false;
					spinlock_unlock_irqrestore(&mem->lock,flags);
					dev_error(dev,"failed to restore remote ownership after device unregister error: %s",strerror(rollback));
					return rollback;
				}
			}
			goto restore;
		}
		mem->registered=false;
	}
	rmtfs_unmap(mem);
	mem->assignment_active=false;
	mem->ownership=hlos_mask;
	flags=spinlock_lock_irqsave(&mem->lock);
	mem->ready=false;
	mem->removing=false;
	spinlock_unlock_irqrestore(&mem->lock,flags);
	return 0;
restore:
	flags=spinlock_lock_irqsave(&mem->lock);
	mem->removing=false;
	mem->ready=was_ready&&mem->registered&&mem->base;
	spinlock_unlock_irqrestore(&mem->lock,flags);
	return r;
}

static const of_match rmtfs_matches[]={
	{"qcom,rmtfs-mem",NULL},
	{"qcom,sharedmem-uio",NULL},
	{NULL,NULL},
};

static driver rmtfs_driver={
	.id="qcom-rmtfs-mem",
	.name="Qualcomm remote-filesystem memory",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_rmtfs_mem),
	.probe=rmtfs_probe,
	.remove=rmtfs_remove,
	.of=(of_match*)rmtfs_matches,
};

REGISTER_DRIVER(rmtfs_driver);
