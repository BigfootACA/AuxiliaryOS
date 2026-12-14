/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm interconnect bandwidth monitor, derived from Linux icc-bwmon. */

#define TAG "qcom-icc-bwmon"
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
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/devfreq_event.h>
#include<platform.h>
#include"bwmon.h"

#define BWMON_HW_TIMER_HZ                 19200000U

#define BWMON_V4_GLOBAL_IRQ_CLEAR         0x108U
#define BWMON_V4_GLOBAL_IRQ_ENABLE        0x10cU
#define BWMON_V4_845_OFFSET               0x100U
#define BWMON_V4_GLOBAL_IRQ_CLEAR_845 \
	(BWMON_V4_GLOBAL_IRQ_CLEAR-BWMON_V4_845_OFFSET)
#define BWMON_V4_GLOBAL_IRQ_ENABLE_845 \
	(BWMON_V4_GLOBAL_IRQ_ENABLE-BWMON_V4_845_OFFSET)

#define BWMON_V4_IRQ_STATUS               0x100U
#define BWMON_V4_IRQ_CLEAR                0x108U
#define BWMON_V4_IRQ_ENABLE               0x10cU
#define BWMON_V5_IRQ_STATUS               0x000U
#define BWMON_V5_IRQ_CLEAR                0x008U
#define BWMON_V5_IRQ_ENABLE               0x00cU
#define BWMON_IRQ_ENABLE_MASK             (BIT(1)|BIT(3))
#define BWMON_IRQ_STATUS_MASK             0x0fU
#define BWMON_IRQ_ENABLE_FIELD            0x0fU

#define BWMON_V4_ENABLE                   0x2a0U
#define BWMON_V5_ENABLE                   0x010U
#define BWMON_ENABLE_ENABLE               BIT(0)
#define BWMON_V4_CLEAR                    0x2a4U
#define BWMON_V5_CLEAR                    0x014U
#define BWMON_CLEAR_CLEAR                 BIT(0)
#define BWMON_CLEAR_CLEAR_ALL             BIT(1)
#define BWMON_V4_SAMPLE_WINDOW            0x2a8U
#define BWMON_V5_SAMPLE_WINDOW            0x020U
#define BWMON_V4_THRESHOLD_HIGH           0x2acU
#define BWMON_V4_THRESHOLD_MED            0x2b0U
#define BWMON_V4_THRESHOLD_LOW            0x2b4U
#define BWMON_V5_THRESHOLD_HIGH           0x024U
#define BWMON_V5_THRESHOLD_MED            0x028U
#define BWMON_V5_THRESHOLD_LOW            0x02cU
#define BWMON_V4_ZONE_ACTIONS             0x2b8U
#define BWMON_V5_ZONE_ACTIONS             0x030U
#define BWMON_V4_THRESHOLD_COUNT          0x2bcU
#define BWMON_V5_THRESHOLD_COUNT          0x034U
#define BWMON_V4_ZONE_MAX                 0x2e0U
#define BWMON_V5_ZONE_MAX                 0x044U

#define BWMON_V4_SAMPLE_WINDOW_MASK       0xffffffU
#define BWMON_V5_SAMPLE_WINDOW_MASK       0xfffffU
#define BWMON_THRESHOLD_COUNT_ZONE0       0xffU
#define BWMON_THRESHOLD_COUNT_ZONE2       0xffU

#define BWMON_ZONE_INCREMENT(zone)        (0x2U<<((zone)*2U))
#define BWMON_ZONE_CLEAR(zone)            (0x1U<<((zone)*2U))
#define BWMON_ZONE0_ACTION                BWMON_ZONE_CLEAR(0)
#define BWMON_ZONE1_ACTION \
	(BWMON_ZONE_INCREMENT(1)|BWMON_ZONE_CLEAR(0))
#define BWMON_ZONE2_ACTION \
	(BWMON_ZONE_INCREMENT(2)|BWMON_ZONE_CLEAR(1)|BWMON_ZONE_CLEAR(0))
#define BWMON_ZONE3_ACTION \
	(BWMON_ZONE_INCREMENT(3)|BWMON_ZONE_CLEAR(2)|BWMON_ZONE_CLEAR(1)|\
	BWMON_ZONE_CLEAR(0))

static const qcom_bwmon_layout bwmon_v4_layout={
	.irq_status=BWMON_V4_IRQ_STATUS,
	.irq_clear=BWMON_V4_IRQ_CLEAR,
	.irq_enable=BWMON_V4_IRQ_ENABLE,
	.enable=BWMON_V4_ENABLE,
	.clear=BWMON_V4_CLEAR,
	.sample_window=BWMON_V4_SAMPLE_WINDOW,
	.threshold_high=BWMON_V4_THRESHOLD_HIGH,
	.threshold_med=BWMON_V4_THRESHOLD_MED,
	.threshold_low=BWMON_V4_THRESHOLD_LOW,
	.zone_actions=BWMON_V4_ZONE_ACTIONS,
	.threshold_count=BWMON_V4_THRESHOLD_COUNT,
	.zone_max=BWMON_V4_ZONE_MAX,
	.sample_window_mask=BWMON_V4_SAMPLE_WINDOW_MASK,
	.irq_shift=4,
};

static const qcom_bwmon_layout bwmon_v5_layout={
	.irq_status=BWMON_V5_IRQ_STATUS,
	.irq_clear=BWMON_V5_IRQ_CLEAR,
	.irq_enable=BWMON_V5_IRQ_ENABLE,
	.enable=BWMON_V5_ENABLE,
	.clear=BWMON_V5_CLEAR,
	.sample_window=BWMON_V5_SAMPLE_WINDOW,
	.threshold_high=BWMON_V5_THRESHOLD_HIGH,
	.threshold_med=BWMON_V5_THRESHOLD_MED,
	.threshold_low=BWMON_V5_THRESHOLD_LOW,
	.zone_actions=BWMON_V5_ZONE_ACTIONS,
	.threshold_count=BWMON_V5_THRESHOLD_COUNT,
	.zone_max=BWMON_V5_ZONE_MAX,
	.sample_window_mask=BWMON_V5_SAMPLE_WINDOW_MASK,
	.irq_shift=0,
};

const qcom_bwmon_data msm8998_bwmon_data={
	.layout=&bwmon_v4_layout,
	.global_irq_clear=BWMON_V4_GLOBAL_IRQ_CLEAR,
	.global_irq_enable=BWMON_V4_GLOBAL_IRQ_ENABLE,
	.sample_ms=4,
	.count_unit_kb=1024,
	.zone1_thres_count=16,
	.zone3_thres_count=1,
	.has_global_irq=true,
	.separate_global=true,
};

const qcom_bwmon_data sdm845_cpu_bwmon_data={
	.layout=&bwmon_v4_layout,
	.global_irq_clear=BWMON_V4_GLOBAL_IRQ_CLEAR_845,
	.global_irq_enable=BWMON_V4_GLOBAL_IRQ_ENABLE_845,
	.sample_ms=4,
	.count_unit_kb=64,
	.zone1_thres_count=16,
	.zone3_thres_count=1,
	.has_global_irq=true,
};

const qcom_bwmon_data sdm845_llcc_bwmon_data={
	.layout=&bwmon_v5_layout,
	.sample_ms=4,
	.count_unit_kb=1024,
	.zone1_thres_count=16,
	.zone3_thres_count=1,
};

const qcom_bwmon_data sc7280_llcc_bwmon_data={
	.layout=&bwmon_v5_layout,
	.sample_ms=4,
	.count_unit_kb=64,
	.zone1_thres_count=16,
	.zone3_thres_count=1,
	.force_clear=true,
};

static uint32_t bwmon_read(qcom_bwmon*bwmon,uint32_t offset){
	return mmio_read32(bwmon->base+offset);
}

static void bwmon_write(qcom_bwmon*bwmon,uint32_t offset,uint32_t value){
	mmio_write32(bwmon->base+offset,value);
}

static void bwmon_update(
	qcom_bwmon*bwmon,uint32_t offset,uint32_t mask,uint32_t value
){
	uint32_t old=bwmon_read(bwmon,offset);
	bwmon_write(bwmon,offset,(old&~mask)|(value&mask));
}

static uint8_t*bwmon_global_base(qcom_bwmon*bwmon){
	return bwmon->data->separate_global?bwmon->global_base:bwmon->base;
}

static void bwmon_global_update(
	qcom_bwmon*bwmon,uint32_t offset,uint32_t mask,uint32_t value
){
	uint8_t*base=bwmon_global_base(bwmon);
	uint32_t old=mmio_read32(base+offset);
	mmio_write32(base+offset,(old&~mask)|(value&mask));
}

/* Keep the monitor, local IRQ and global IRQ writes ordered across regions. */
static void bwmon_disable_hw(qcom_bwmon*bwmon){
	const qcom_bwmon_layout*layout=bwmon->data->layout;
	/* Stop every zone, including any a previous system enabled. */
	uint32_t irq_mask=BWMON_IRQ_ENABLE_FIELD<<layout->irq_shift;
	if(bwmon->data->has_global_irq){
		bwmon_global_update(bwmon,bwmon->data->global_irq_enable,BIT(0),0);
		mem_barrier();
	}
	bwmon_update(bwmon,layout->irq_enable,irq_mask,0);
	mem_barrier();
	bwmon_write(bwmon,layout->enable,0);
	mem_barrier();
}

static void bwmon_clear_counters(qcom_bwmon*bwmon,bool clear_all){
	uint32_t value=BWMON_CLEAR_CLEAR;
	if(clear_all)value|=BWMON_CLEAR_CLEAR_ALL;
	bwmon_write(bwmon,bwmon->data->layout->clear,value);
	mem_barrier();
	if(bwmon->data->force_clear){
		bwmon_write(bwmon,bwmon->data->layout->clear,0);
		mem_barrier();
	}
}

static void bwmon_clear_irq(qcom_bwmon*bwmon){
	const qcom_bwmon_layout*layout=bwmon->data->layout;
	bwmon_write(bwmon,layout->irq_clear,BWMON_IRQ_STATUS_MASK<<layout->irq_shift);
	mem_barrier();
	if(bwmon->data->force_clear){
		bwmon_write(bwmon,layout->irq_clear,0);
		mem_barrier();
	}
	if(bwmon->data->has_global_irq){
		mmio_write32(bwmon_global_base(bwmon)+bwmon->data->global_irq_clear,BIT(0));
		mem_barrier();
	}
}

static void bwmon_enable_hw(qcom_bwmon*bwmon){
	const qcom_bwmon_layout*layout=bwmon->data->layout;
	uint32_t irq_mask=BWMON_IRQ_ENABLE_MASK<<layout->irq_shift;
	if(bwmon->data->has_global_irq){
		bwmon_global_update(bwmon,bwmon->data->global_irq_enable,BIT(0),BIT(0));
		mem_barrier();
	}
	bwmon_update(bwmon,layout->irq_enable,irq_mask,irq_mask);
	mem_barrier();
	bwmon_write(bwmon,layout->enable,BWMON_ENABLE_ENABLE);
	mem_barrier();
}

static void bwmon_program(qcom_bwmon*bwmon){
	const qcom_bwmon_data*data=bwmon->data;
	const qcom_bwmon_layout*layout=data->layout;
	uint32_t window=(uint32_t)(((uint64_t)data->sample_ms*
		BWMON_HW_TIMER_HZ)/BWMON_MSEC_PER_SEC);
	uint32_t actions=BWMON_ZONE0_ACTION|(BWMON_ZONE1_ACTION<<8)|
		(BWMON_ZONE2_ACTION<<16)|(BWMON_ZONE3_ACTION<<24);
	uint32_t counts=BWMON_THRESHOLD_COUNT_ZONE0|
		((uint32_t)data->zone1_thres_count<<8)|
		(BWMON_THRESHOLD_COUNT_ZONE2<<16)|
		((uint32_t)data->zone3_thres_count<<24);
	bwmon_update(bwmon,layout->sample_window,layout->sample_window_mask,window);
	bwmon_update(bwmon,layout->threshold_high,BWMON_THRESHOLD_MASK,bwmon->threshold);
	bwmon_update(bwmon,layout->threshold_med,BWMON_THRESHOLD_MASK,bwmon->threshold);
	bwmon_update(bwmon,layout->threshold_low,BWMON_THRESHOLD_MASK,0);
	bwmon_write(bwmon,layout->threshold_count,counts);
	bwmon_write(bwmon,layout->zone_actions,actions);
	mem_barrier();
}

static void bwmon_restart(qcom_bwmon*bwmon){
	bwmon_disable_hw(bwmon);
	bwmon_clear_counters(bwmon,true);
	bwmon_program(bwmon);
	bwmon_clear_irq(bwmon);
	bwmon->cached_max=0;
	bwmon_enable_hw(bwmon);
}

void bwmon_stop(qcom_bwmon*bwmon){
	bwmon_disable_hw(bwmon);
	bwmon_clear_counters(bwmon,true);
	bwmon_clear_irq(bwmon);
	bwmon->cached_max=0;
}

static uint32_t bwmon_read_max(qcom_bwmon*bwmon){
	uint32_t maximum=0;
	for(unsigned zone=0;zone<BWMON_ZONE_COUNT;zone++){
		uint32_t value=bwmon_read(bwmon,bwmon->data->layout->zone_max+zone*sizeof(uint32_t));
		value&=BWMON_THRESHOLD_MASK;
		if(value>maximum)maximum=value;
	}
	return maximum;
}

static int bwmon_event_enable(devfreq_event_device*event){
	qcom_bwmon*bwmon=devfreq_event_get_drvdata(event);
	uintn_t flags;
	if(unlikely(!bwmon))return EINVAL;
	flags=spinlock_lock_irqsave(&bwmon->state_lock);
	if(bwmon->enabled||bwmon->stopping){
		spinlock_unlock_irqrestore(&bwmon->state_lock,flags);
		return bwmon->stopping?ENODEV:EINVAL;
	}
	bwmon->enabled=true;
	bwmon_restart(bwmon);
	spinlock_unlock_irqrestore(&bwmon->state_lock,flags);
	return 0;
}

static int bwmon_event_disable(devfreq_event_device*event){
	qcom_bwmon*bwmon=devfreq_event_get_drvdata(event);
	uintn_t flags;
	if(unlikely(!bwmon))return EINVAL;
	flags=spinlock_lock_irqsave(&bwmon->state_lock);
	if(!bwmon->enabled){
		spinlock_unlock_irqrestore(&bwmon->state_lock,flags);
		return EINVAL;
	}
	bwmon->enabled=false;
	bwmon_stop(bwmon);
	spinlock_unlock_irqrestore(&bwmon->state_lock,flags);
	return 0;
}

static int bwmon_event_reset(devfreq_event_device*event){
	qcom_bwmon*bwmon=devfreq_event_get_drvdata(event);
	uintn_t flags;
	if(unlikely(!bwmon))return EINVAL;
	flags=spinlock_lock_irqsave(&bwmon->state_lock);
	if(!bwmon->enabled||bwmon->stopping){
		spinlock_unlock_irqrestore(&bwmon->state_lock,flags);
		return bwmon->stopping?ENODEV:EINVAL;
	}
	bwmon_restart(bwmon);
	spinlock_unlock_irqrestore(&bwmon->state_lock,flags);
	return 0;
}

static int bwmon_event_get(
	devfreq_event_device*event,devfreq_event_data*event_data
){
	qcom_bwmon*bwmon=devfreq_event_get_drvdata(event);
	uint32_t maximum;
	uintn_t flags;
	if(unlikely(!bwmon||!event_data))return EINVAL;
	flags=spinlock_lock_irqsave(&bwmon->state_lock);
	if(!bwmon->enabled||bwmon->stopping){
		spinlock_unlock_irqrestore(&bwmon->state_lock,flags);
		return bwmon->stopping?ENODEV:EINVAL;
	}
	bwmon_disable_hw(bwmon);
	maximum=bwmon_read_max(bwmon);
	if(bwmon->cached_max>maximum)maximum=bwmon->cached_max;
	bwmon_clear_counters(bwmon,true);
	bwmon_clear_irq(bwmon);
	bwmon->cached_max=0;
	bwmon_enable_hw(bwmon);
	spinlock_unlock_irqrestore(&bwmon->state_lock,flags);

	/* Zone max is encoded as count units minus one. */
	event_data->load_count=((uint64_t)maximum+1U)*
		bwmon->data->count_unit_kb*1024U;
	event_data->total_count=((uint64_t)bwmon->data->sample_ms*
		BWMON_HW_TIMER_HZ)/BWMON_MSEC_PER_SEC;
	return 0;
}

const devfreq_event_ops bwmon_event_ops={
	.enable=bwmon_event_enable,
	.disable=bwmon_event_disable,
	.reset=bwmon_event_reset,
	.set_event=bwmon_event_reset,
	.get_event=bwmon_event_get,
};

bool bwmon_irq(unsigned irq,void*arg){
	qcom_bwmon*bwmon=arg;
	const qcom_bwmon_layout*layout;
	uint32_t status,maximum;
	uintn_t flags;
	(void)irq;
	if(unlikely(!bwmon))return false;
	flags=spinlock_lock_irqsave(&bwmon->state_lock);
	layout=bwmon->data->layout;
	status=(bwmon_read(bwmon,layout->irq_status)>>layout->irq_shift)&0xfU;
	if(!status){
		spinlock_unlock_irqrestore(&bwmon->state_lock,flags);
		return false;
	}
	/* Zone 0/2 and late disabled-state status must not poison a shared IRQ. */
	if(!bwmon->enabled||bwmon->stopping){
		bwmon_disable_hw(bwmon);
		bwmon_clear_irq(bwmon);
		spinlock_unlock_irqrestore(&bwmon->state_lock,flags);
		return true;
	}
	bwmon_disable_hw(bwmon);
	maximum=bwmon_read_max(bwmon);
	if(maximum>bwmon->cached_max)bwmon->cached_max=maximum;
	bwmon_clear_counters(bwmon,false);
	bwmon_clear_irq(bwmon);
	bwmon_enable_hw(bwmon);
	spinlock_unlock_irqrestore(&bwmon->state_lock,flags);
	return true;
}

int bwmon_parse_min_bw(qcom_bwmon*bwmon,uint32_t*minimum){
	const fdt32_t*property;
	of_phandle_args table;
	fdt tree;
	uint32_t value,best=UINT32_MAX;
	int child,length,r;
	bool found=false;
	if(unlikely(!bwmon||!minimum))return EINVAL;
	if((r=of_parse_phandle_with_fixed_args(&bwmon->dev->of,"operating-points-v2",0,0,&table))!=0)return r;
	tree=of_node_get_fdt(&table.node);
	if(!tree||fdt_node_check_compatible(tree,table.node.node,"operating-points-v2")!=0)return EINVAL;
	fdt_for_each_subnode(child,tree,table.node.node){
		if(!fdt_is_enabled(tree,child))continue;
		property=fdt_getprop(tree,child,"opp-peak-kBps",&length);
		if(!property||length!=(int)sizeof(*property))return EINVAL;
		value=fdt32_to_cpu(*property);
		if(!value)return EINVAL;
		if(value<best)best=value;
		found=true;
	}
	if(!found)return ENODEV;
	*minimum=best;
	return 0;
}
