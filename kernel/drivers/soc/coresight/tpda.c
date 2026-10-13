/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "coresight-tpda"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/bus/amba.h>
#include<kernel/soc/coresight.h>

#define TPDA_CR 0x000U
#define TPDA_PORT_CR(n) (0x004U+4U*(n))
#define TPDA_FPID_CR 0x084U
#define TPDA_SYNCR 0x08cU

#define TPDA_CR_FLUSH_REQUEST BIT(0)
#define TPDA_CR_FREQUENCY_TIMESTAMP BIT(2)
#define TPDA_CR_FREQUENCY_REQUEST BIT(3)
#define TPDA_CR_FLAG_REQUEST BIT(4)
#define TPDA_CR_SYNCHRONIZE_REQUEST BIT(5)
#define TPDA_CR_ATID (0x7fU<<6)
#define TPDA_CR_CMB_CHANNEL_PAIR BIT(20)
#define TPDA_PORT_ENABLE BIT(0)
#define TPDA_PORT_CMB_SIZE (3U<<6)
#define TPDA_PORT_DSB_SIZE BIT(8)
#define TPDA_SYNCR_COUNT 0xfffU
#define TPDA_SYNCR_PACKET_MODE BIT(12)
#define TPDA_MAX_PORTS 32U

typedef struct coresight_tpda{
	device*dev;
	amba_device amba;
	coresight_device*csdev;
	spinlock lock;
	coresight_tpda_config config;
	unsigned refs[TPDA_MAX_PORTS];
	unsigned active_ports;
	unsigned atid;
	bool amba_ready;
	bool trace_id_ready;
	bool registered;
	struct coresight_tpda*next;
}coresight_tpda;

static spinlock tpda_registry_lock=spinlock_initiator;
static coresight_tpda*tpda_registry;

static const amba_id tpda_ids[]={
	{.id=0x000f0f00U,.mask=0x000fff00U},
};

static coresight_tpda*tpda_find_locked(device*dev){
	coresight_tpda*tpda;
	for(tpda=tpda_registry;tpda&&tpda->dev!=dev;tpda=tpda->next);
	return tpda&&tpda->registered?tpda:NULL;
}

static int tpda_upstream_element_bits(
	coresight_tpda*tpda,unsigned port,uint32_t*dsb_bits,uint32_t*cmb_bits
){
	coresight_device*dynamic=NULL,*fixed=NULL,*source;
	int dynamic_r,fixed_r;
	dynamic_r=coresight_find_upstream(tpda->csdev,port,"qcom,coresight-tpdm",&dynamic);
	fixed_r=coresight_find_upstream(tpda->csdev,port,"qcom,coresight-static-tpdm",&fixed);
	if(dynamic_r!=0&&dynamic_r!=ENOENT)return dynamic_r;
	if(fixed_r!=0&&fixed_r!=ENOENT)return fixed_r;
	if(dynamic&&fixed)return EEXIST;
	if(!(source=dynamic?:fixed))return ENOENT;
	return coresight_tpdm_element_bits(source,dsb_bits,cmb_bits);
}

static int tpda_port_value(coresight_tpda*tpda,unsigned port,uint32_t*result){
	uint32_t dsb_bits=0,cmb_bits=0,value=0;
	int r;
	if((r=tpda_upstream_element_bits(tpda,port,&dsb_bits,&cmb_bits))!=0)
		return r;
	if(
		(dsb_bits&&dsb_bits!=32U&&dsb_bits!=64U)||
		(cmb_bits&&cmb_bits!=8U&&cmb_bits!=32U&&cmb_bits!=64U)||(!dsb_bits&&!cmb_bits)
	)return EINVAL;
	if(dsb_bits==64U)value|=TPDA_PORT_DSB_SIZE;
	if(cmb_bits==32U)value|=1U<<6;
	else if(cmb_bits==64U)value|=2U<<6;
	*result=value;
	return 0;
}

static void tpda_program_global(coresight_tpda*tpda){
	uint32_t value=(tpda->atid&0x7fU)<<6;
	if(tpda->config.trigger_async)value|=TPDA_CR_SYNCHRONIZE_REQUEST;
	if(tpda->config.trigger_flag_timestamp)value|=TPDA_CR_FLAG_REQUEST;
	if(tpda->config.trigger_frequency)value|=TPDA_CR_FREQUENCY_REQUEST;
	if(tpda->config.frequency_timestamp)value|=TPDA_CR_FREQUENCY_TIMESTAMP;
	if(tpda->config.cmb_channel_pair)value|=TPDA_CR_CMB_CHANNEL_PAIR;
	mmio_write32(tpda->amba.base+TPDA_CR,value);
	if(tpda->config.trigger_flag_timestamp)
		mmio_write32(tpda->amba.base+TPDA_FPID_CR,0);
	value=tpda->config.synchronize_count;
	if(!value)value=TPDA_SYNCR_COUNT;
	if(tpda->config.synchronize_by_packet)value|=TPDA_SYNCR_PACKET_MODE;
	mmio_write32(tpda->amba.base+TPDA_SYNCR,value);
}

static int tpda_link_enable(
	coresight_device*csdev,unsigned in_port,unsigned out_port
){
	coresight_tpda*tpda=coresight_get_private(csdev);
	uint32_t port_value;
	bool first;
	int r=0;
	(void)out_port;
	if(unlikely(!tpda||in_port>=TPDA_MAX_PORTS))return EINVAL;
	spinlock_lock(&tpda->lock);
	if(tpda->refs[in_port]==UINT_MAX){
		r=EOVERFLOW;
		goto done;
	}
	if(tpda->refs[in_port]){
		tpda->refs[in_port]++;
		goto done;
	}
	if((r=tpda_port_value(tpda,in_port,&port_value))!=0)goto done;
	first=!tpda->active_ports;
	if(first){
		if((r=amba_device_power_get(&tpda->amba))!=0)goto done;
		if((r=coresight_claim_device(tpda->csdev))!=0){
			(void)amba_device_power_put(&tpda->amba);
			goto done;
		}
	}
	coresight_unlock(tpda->amba.base);
	if(first)tpda_program_global(tpda);
	port_value|=mmio_read32(tpda->amba.base+TPDA_PORT_CR(in_port))&
		~(TPDA_PORT_DSB_SIZE|TPDA_PORT_CMB_SIZE|TPDA_PORT_ENABLE);
	port_value|=TPDA_PORT_ENABLE;
	mmio_write32(tpda->amba.base+TPDA_PORT_CR(in_port),port_value);
	coresight_lock(tpda->amba.base);
	tpda->refs[in_port]=1,tpda->active_ports++;
	done:
	spinlock_unlock(&tpda->lock);
	return r;
}

static int tpda_link_disable(
	coresight_device*csdev,unsigned in_port,unsigned out_port
){
	coresight_tpda*tpda=coresight_get_private(csdev);
	uint32_t value;
	(void)out_port;
	if(unlikely(!tpda||in_port>=TPDA_MAX_PORTS))return EINVAL;
	spinlock_lock(&tpda->lock);
	if(!tpda->refs[in_port]){
		spinlock_unlock(&tpda->lock);
		return EINVAL;
	}
	if(--tpda->refs[in_port]==0){
		coresight_unlock(tpda->amba.base);
		value=mmio_read32(tpda->amba.base+TPDA_PORT_CR(in_port));
		mmio_write32(tpda->amba.base+TPDA_PORT_CR(in_port),value&~TPDA_PORT_ENABLE);
		coresight_lock(tpda->amba.base);
		tpda->active_ports--;
		if(!tpda->active_ports){
			coresight_disclaim_device(tpda->csdev);
			(void)amba_device_power_put(&tpda->amba);
		}
	}
	spinlock_unlock(&tpda->lock);
	return 0;
}

static const coresight_ops tpda_ops={
	.link_enable=tpda_link_enable,
	.link_disable=tpda_link_disable,
};

int coresight_tpda_configure(device*dev,const coresight_tpda_config*config){
	coresight_tpda*tpda;
	int r=0;
	if(unlikely(!dev||!config||config->synchronize_count>TPDA_SYNCR_COUNT))
		return EINVAL;
	spinlock_lock(&tpda_registry_lock);
	if(!(tpda=tpda_find_locked(dev)))r=ENOENT;
	else{
		spinlock_lock(&tpda->lock);
		if(tpda->active_ports)r=EBUSY;
		else memcpy(&tpda->config,config,sizeof(tpda->config));
		spinlock_unlock(&tpda->lock);
	}
	spinlock_unlock(&tpda_registry_lock);
	return r;
}

int coresight_tpda_flush(device*dev){
	coresight_tpda*tpda;
	uint32_t value;
	int r=0;
	if(unlikely(!dev))return EINVAL;
	spinlock_lock(&tpda_registry_lock);
	if(!(tpda=tpda_find_locked(dev)))r=ENOENT;
	else{
		spinlock_lock(&tpda->lock);
		if(!tpda->active_ports)r=EACCES;
		else{
			coresight_unlock(tpda->amba.base);
			value=mmio_read32(tpda->amba.base+TPDA_CR);
			mmio_write32(tpda->amba.base+TPDA_CR,value|TPDA_CR_FLUSH_REQUEST);
			coresight_lock(tpda->amba.base);
		}
		spinlock_unlock(&tpda->lock);
	}
	spinlock_unlock(&tpda_registry_lock);
	return r;
}

static int tpda_probe(device*dev){
	coresight_tpda*tpda;
	coresight_desc desc;
	int trace_id,r;
	if(unlikely(!dev||!(tpda=dev->data)))return EINVAL;
	memzero(tpda,sizeof(*tpda));
	tpda->dev=dev,tpda->config.frequency_timestamp=true;
	spinlock_init(&tpda->lock);
	if((r=amba_device_init(&tpda->amba,dev,tpda_ids,ARRAY_SIZE(tpda_ids)))!=0)return r;
	tpda->amba_ready=true;
	trace_id=coresight_trace_id_get();
	if(trace_id<0||trace_id>0x6fU){
		r=trace_id<0?-trace_id:ERANGE;
		goto fail;
	}
	tpda->atid=(unsigned)trace_id,tpda->trace_id_ready=true;
	desc=(coresight_desc){
		.dev=dev,
		.amba=&tpda->amba,
		.type=CORESIGHT_DEV_LINK,
		.ops=&tpda_ops,
		.private=tpda,
	};
	if(!(tpda->csdev=coresight_register(&desc))){
		r=errno?:ENOMEM;
		goto fail;
	}
	coresight_disclaim_device(tpda->csdev);
	(void)amba_device_power_put(&tpda->amba);
	spinlock_lock(&tpda_registry_lock);
	tpda->registered=true,tpda->next=tpda_registry,tpda_registry=tpda;
	spinlock_unlock(&tpda_registry_lock);
	dev_info(dev,"TPDA trace ID %#x",tpda->atid);
	return 0;

	fail:
	if(tpda->csdev){
		(void)coresight_unregister(tpda->csdev);
		tpda->csdev=NULL;
	}
	if(tpda->trace_id_ready){
		coresight_trace_id_put(tpda->atid);
		tpda->trace_id_ready=false;
	}
	if(tpda->amba_ready){
		(void)amba_device_cleanup(&tpda->amba);
		tpda->amba_ready=false;
	}
	return r;
}

static int tpda_remove(device*dev){
	coresight_tpda*tpda=dev?dev->data:NULL;
	coresight_tpda**at;
	int r;
	if(unlikely(!tpda))return EINVAL;
	if(tpda->csdev){
		if((r=coresight_unregister(tpda->csdev))!=0)return r;
		tpda->csdev=NULL;
	}
	spinlock_lock(&tpda_registry_lock);
	for(at=&tpda_registry;*at&&*at!=tpda;at=&(*at)->next);
	if(*at)*at=tpda->next;
	tpda->registered=false,tpda->next=NULL;
	spinlock_unlock(&tpda_registry_lock);
	if(tpda->amba_ready){
		if((r=amba_device_cleanup(&tpda->amba))!=0)return r;
		tpda->amba_ready=false;
	}
	if(tpda->trace_id_ready){
		coresight_trace_id_put(tpda->atid);
		tpda->trace_id_ready=false;
	}
	return 0;
}

static of_match tpda_matches[]={
	{.compatible="qcom,coresight-tpda"},
	{NULL,NULL},
};

static driver coresight_tpda_driver={
	.id="coresight-tpda",
	.name="Qualcomm CoreSight TPDA",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(coresight_tpda),
	.of=tpda_matches,
	.probe=tpda_probe,
	.remove=tpda_remove,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(coresight_tpda_driver);
