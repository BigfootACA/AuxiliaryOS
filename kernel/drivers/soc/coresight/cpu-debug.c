/* SPDX-License-Identifier: GPL-2.0-only */
/* Arm CoreSight per-CPU external debug sampler, based on Linux mainline. */

#define TAG "coresight-cpu-debug"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/cpu.h>
#include<kernel/bus/amba.h>
#include<kernel/soc/coresight.h>
#include<platform.h>

#define EDPCSR                         0x0a0U
#define EDCIDSR                        0x0a4U
#define EDVIDSR                        0x0a8U
#define EDPCSR_HI                      0x0acU
#define EDOSLAR                        0x300U
#define EDPRCR                         0x310U
#define EDPRSR                         0x314U
#define EDDEVID1                       0xfc4U
#define EDDEVID                        0xfc8U

#define EDPCSR_PROHIBITED              UINT32_MAX
#define EDPCSR_THUMB                   BIT(0)
#define EDPCSR_ARM_INST_MASK           UINT32_C(0xfffffffc)
#define EDPCSR_THUMB_INST_MASK         UINT32_C(0xfffffffe)
#define EDPRCR_COREPURQ                BIT(3)
#define EDPRCR_CORENPDRQ               BIT(0)
#define EDPRSR_DLK                     BIT(6)
#define EDPRSR_PU                      BIT(0)
#define EDDEVID1_PCSR_OFFSET_MASK      0x0fU
#define EDDEVID1_PCSR_OFFSET_INS_SET   0x00U
#define EDDEVID1_PCSR_NO_AARCH32       0x02U
#define EDDEVID_PCSAMPLE_MODE_MASK     0x0fU
#define EDDEVID_IMPL_EDPCSR            0x01U
#define EDDEVID_IMPL_EDPCSR_EDCIDSR    0x02U
#define EDDEVID_IMPL_FULL              0x03U
#define DEBUG_POWER_POLL_US            1000U
#define DEBUG_POWER_TIMEOUT_US         32000U
#define CPU_DEBUG_DEVARCH              UINT32_C(0x47706a15)
#define CPU_DEBUG_DEVARCH_MASK         UINT32_C(0xfff0ffff)
#define CPU_DEBUG_DEVTYPE              0x15U

struct coresight_cpu_debug{
	device*dev;
	amba_device amba;
	cpu*processor;
	mutex lock;
	bool edpcsr_present;
	bool edcidsr_present;
	bool edvidsr_present;
	bool pc_has_offset;
	bool registered;
	unsigned users;
	coresight_cpu_debug*next;
};

static spinlock debug_registry_lock=spinlock_initiator;
static coresight_cpu_debug*debug_registry;

#define CPU_DEBUG_ID(_id) \
	{.id=(_id),.mask=0x000fffffU}
#define CPU_DEBUG_UCI_ID(_id) \
	{\
		.id=(_id),\
		.mask=0x000fffffU,\
		.devarch=CPU_DEBUG_DEVARCH,\
		.devarch_mask=CPU_DEBUG_DEVARCH_MASK,\
		.devtype=CPU_DEBUG_DEVTYPE,\
	}

static const amba_id cpu_debug_ids[]={
	CPU_DEBUG_ID(0x000bbd03U), /* Cortex-A53 */
	CPU_DEBUG_ID(0x000bbd07U), /* Cortex-A57 */
	CPU_DEBUG_ID(0x000bbd08U), /* Cortex-A72 */
	CPU_DEBUG_ID(0x000bbd09U), /* Cortex-A73 */
	CPU_DEBUG_UCI_ID(0x000f0205U), /* Qualcomm Kryo */
	CPU_DEBUG_UCI_ID(0x000f0211U), /* Qualcomm Kryo */
};

#undef CPU_DEBUG_ID
#undef CPU_DEBUG_UCI_ID

static int cpu_debug_find_cpu(device*dev,cpu**result){
	of_phandle_args target;
	fdt tree;
	int r;
	if((r=of_parse_phandle_with_fixed_args(&dev->of,"cpu",0,0,&target))!=0)return r;
	tree=of_node_get_fdt(&target.node);
	for(size_t index=0;index<ARRAY_SIZE(cpus_virt_map);index++){
		cpu*processor=cpus_virt_map[index];
		if(processor&&of_node_get_fdt(&processor->of)==tree&&
		processor->of.node==target.node.node){
			*result=processor;
			return 0;
		}
	}
	return EPROBE_DEFER;
}

static void cpu_debug_identify(coresight_cpu_debug*debug){
	uint32_t mode,offset;
	coresight_unlock(debug->amba.base);
	mode=mmio_read32(debug->amba.base+EDDEVID)&
		EDDEVID_PCSAMPLE_MODE_MASK;
	offset=mmio_read32(debug->amba.base+EDDEVID1)&
		EDDEVID1_PCSR_OFFSET_MASK;
	coresight_lock(debug->amba.base);
	debug->edvidsr_present=mode==EDDEVID_IMPL_FULL;
	debug->edcidsr_present=mode==EDDEVID_IMPL_FULL||
		mode==EDDEVID_IMPL_EDPCSR_EDCIDSR;
	if(mode>=EDDEVID_IMPL_EDPCSR&&mode<=EDDEVID_IMPL_FULL){
#if defined(__aarch64__)
		debug->edpcsr_present=offset!=0U;
#else
		debug->edpcsr_present=offset!=EDDEVID1_PCSR_NO_AARCH32;
#endif
		debug->pc_has_offset=offset==EDDEVID1_PCSR_OFFSET_INS_SET;
	}
}

static int cpu_debug_power_up(coresight_cpu_debug*debug,uint32_t*status){
	uint32_t control;
	unsigned elapsed;
	for(unsigned attempt=0;attempt<2U;attempt++){
		control=mmio_read32(debug->amba.base+EDPRCR);
		mmio_write32(debug->amba.base+EDPRCR,control|EDPRCR_COREPURQ);
		mem_barrier();
		for(elapsed=0;elapsed<DEBUG_POWER_TIMEOUT_US;
		elapsed+=DEBUG_POWER_POLL_US){
			*status=mmio_read32(debug->amba.base+EDPRSR);
			if(*status&EDPRSR_PU)break;
			usleep(DEBUG_POWER_POLL_US);
		}
		if(!(*status&EDPRSR_PU))return ETIMEDOUT;
		control=mmio_read32(debug->amba.base+EDPRCR);
		mmio_write32(debug->amba.base+EDPRCR,control|EDPRCR_COREPURQ|
			EDPRCR_CORENPDRQ);
		mem_barrier();
		*status=mmio_read32(debug->amba.base+EDPRSR);
		if(*status&EDPRSR_PU)return 0;
	}
	return EIO;
}

coresight_cpu_debug*coresight_cpu_debug_get(cpu*processor){
	coresight_cpu_debug*debug;
	int error=ENOENT;
	if(unlikely(!processor)){
		SETERR(EINVAL);
		return NULL;
	}
	spinlock_lock(&debug_registry_lock);
	for(debug=debug_registry;debug&&debug->processor!=processor;
	debug=debug->next);
	if(debug&&debug->registered){
		if(debug->users==UINT_MAX)debug=NULL,error=EOVERFLOW;
		else debug->users++,error=0;
	}else debug=NULL;
	spinlock_unlock(&debug_registry_lock);
	if(!debug)SETERR(error);
	return debug;
}

void coresight_cpu_debug_put(coresight_cpu_debug*debug){
	if(!debug)return;
	spinlock_lock(&debug_registry_lock);
	if(debug->users)debug->users--;
	spinlock_unlock(&debug_registry_lock);
}

int coresight_cpu_debug_read(
	coresight_cpu_debug*debug,coresight_cpu_debug_sample*sample
){
	uint32_t saved_control,pc_low,status=0;
	int r;
	if(unlikely(!debug||!sample))return EINVAL;
	memzero(sample,sizeof(*sample));
	spinlock_lock(&debug_registry_lock);
	if(!debug->registered||!debug->users){
		spinlock_unlock(&debug_registry_lock);
		return ENODEV;
	}
	spinlock_unlock(&debug_registry_lock);
	if((r=mutex_lock(&debug->lock))!=0)return r;
	if((r=amba_device_power_get(&debug->amba))!=0)goto done;
	coresight_unlock(debug->amba.base);
	mmio_write32(debug->amba.base+EDOSLAR,0);
	mem_barrier();
	saved_control=mmio_read32(debug->amba.base+EDPRCR);
	r=cpu_debug_power_up(debug,&status);
	sample->status=status;
	sample->powered=!!(status&EDPRSR_PU);
	sample->double_locked=!!(status&EDPRSR_DLK);
	if(r||!sample->powered||sample->double_locked)goto restore;
	pc_low=mmio_read32(debug->amba.base+EDPCSR);
	if(pc_low==EDPCSR_PROHIBITED){
		r=EACCES;
		goto restore;
	}
#if defined(__aarch64__)
	sample->pc=(uint64_t)pc_low|
		((uint64_t)mmio_read32(debug->amba.base+EDPCSR_HI)<<32);
#else
	sample->pc=pc_low;
	if(debug->pc_has_offset){
		if(pc_low&EDPCSR_THUMB)
			sample->pc=(pc_low&EDPCSR_THUMB_INST_MASK)-4U;
		else if(!(pc_low&BIT(1)))
			sample->pc=(pc_low&EDPCSR_ARM_INST_MASK)-8U;
	}
#endif
	sample->pc_valid=true;
	if(debug->edcidsr_present){
		sample->context_id=mmio_read32(debug->amba.base+EDCIDSR);
		sample->context_id_valid=true;
	}
	if(debug->edvidsr_present){
		sample->virtual_id=mmio_read32(debug->amba.base+EDVIDSR);
		sample->virtual_id_valid=true;
	}
	restore:
	mmio_write32(debug->amba.base+EDPRCR,saved_control);
	mem_barrier();
	coresight_lock(debug->amba.base);
	(void)amba_device_power_put(&debug->amba);
	done:
	mutex_unlock(&debug->lock);
	return r;
}

static int cpu_debug_probe(device*dev){
	coresight_cpu_debug*debug;
	int r;
	if(unlikely(!dev||!(debug=dev->data)))return EINVAL;
	memzero(debug,sizeof(*debug));
	debug->dev=dev;
	mutex_init(&debug->lock,"coresight-cpu-debug");
	if((r=cpu_debug_find_cpu(dev,&debug->processor))!=0)return r;
	if((r=amba_device_init(&debug->amba,dev,cpu_debug_ids,ARRAY_SIZE(cpu_debug_ids)))!=0)return r;
	cpu_debug_identify(debug);
	if(!debug->edpcsr_present){
		r=ENXIO;
		goto fail;
	}
	coresight_disclaim(debug->amba.base);
	(void)amba_device_power_put(&debug->amba);
	spinlock_lock(&debug_registry_lock);
	for(coresight_cpu_debug*iterator=debug_registry;iterator;
	iterator=iterator->next)if(iterator->processor==debug->processor){
		spinlock_unlock(&debug_registry_lock);
		r=EEXIST;
		goto fail;
	}
	debug->registered=true,debug->next=debug_registry;
	debug_registry=debug;
	spinlock_unlock(&debug_registry_lock);
	dev_info(
		dev,"CPU%u external debug sampler%s%s",
		(unsigned)debug->processor->index,debug->edcidsr_present?", context ID":"",debug->edvidsr_present?", virtual ID":""
	);
	return 0;
	fail:
	(void)amba_device_cleanup(&debug->amba);
	return r;
}

static int cpu_debug_remove(device*dev){
	coresight_cpu_debug*debug=dev?dev->data:NULL;
	coresight_cpu_debug**at;
	int r;
	if(unlikely(!debug))return EINVAL;
	spinlock_lock(&debug_registry_lock);
	if(debug->users){
		spinlock_unlock(&debug_registry_lock);
		return EBUSY;
	}
	for(at=&debug_registry;*at&&*at!=debug;at=&(*at)->next);
	if(!*at||!debug->registered){
		spinlock_unlock(&debug_registry_lock);
		return ENOENT;
	}
	*at=debug->next;
	debug->next=NULL,debug->registered=false;
	spinlock_unlock(&debug_registry_lock);
	if((r=amba_device_cleanup(&debug->amba))!=0){
		spinlock_lock(&debug_registry_lock);
		debug->registered=true,debug->next=debug_registry;
		debug_registry=debug;
		spinlock_unlock(&debug_registry_lock);
		return r;
	}
	return 0;
}

static of_match cpu_debug_matches[]={
	{.compatible="arm,coresight-cpu-debug"},
	{NULL,NULL},
};

static driver cpu_debug_driver={
	.id="coresight-cpu-debug",
	.name="Arm CoreSight CPU debug",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(coresight_cpu_debug),
	.of=cpu_debug_matches,
	.probe=cpu_debug_probe,
	.remove=cpu_debug_remove,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(cpu_debug_driver);
