/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm RPM power domains, adapted from Linux rpmpd.c.
 */

#define TAG "qcom-rpmpd"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/task/sync.h>
#include<kernel/power/power_domain.h>
#include"../../../soc/qcom/smd-rpm/smd-rpm.h"
#include"rpmpd.h"

typedef struct __attribute__((packed)) rpmpd_req{
	uint32_t key;
	uint32_t nbytes;
	uint32_t value;
}rpmpd_req;

static mutex rpmpd_lock=mutex_initiator("qcom-rpmpd");
static rpmpd_provider_data*rpmpd_providers;
static bool rpmpd_boot_synced;

static uint32_t rpmpd_le32(uint32_t value){
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static bool rpmpd_floor_key(const struct rpmpd*pd){
	return pd->hw->key==rpmpd_le32(RPMPD_KEY_FLOOR_CORNER)||
		pd->hw->key==rpmpd_le32(RPMPD_KEY_FLOOR_LEVEL);
}

static uint32_t rpmpd_max(uint32_t first,uint32_t second){
	return first>second?first:second;
}

static int rpmpd_send(struct rpmpd*pd,int state,uint32_t key,uint32_t value){
	rpmpd_req req={
		.key=rpmpd_le32(key),
		.nbytes=rpmpd_le32(sizeof(uint32_t)),
		.value=rpmpd_le32(value),
	};
	return qcom_rpm_smd_write(pd->rpm,state,pd->hw->res_type,
		pd->hw->res_id,&req,sizeof(req));
}

static int rpmpd_send_enable(struct rpmpd*pd,bool enable){
	return rpmpd_send(pd,QCOM_SMD_RPM_ACTIVE_STATE,
		RPMPD_KEY_ENABLE,enable?1U:0U);
}

static void rpmpd_active_sleep(struct rpmpd*pd,uint32_t corner,
	uint32_t*active,uint32_t*sleep){
	*active=corner;
	*sleep=pd->hw->active_only?0U:corner;
}

static int rpmpd_aggregate_corner(struct rpmpd*pd){
	struct rpmpd*peer=pd->peer;
	uint32_t active,sleep,this_active,this_sleep;
	uint32_t peer_active=0,peer_sleep=0;
	int r;

	if(!pd->state_synced){
		this_active=this_sleep=pd->desc->max_state;
	}else rpmpd_active_sleep(pd,pd->corner,&this_active,&this_sleep);
	if(peer&&peer->enabled)
		rpmpd_active_sleep(peer,peer->corner,&peer_active,&peer_sleep);
	active=rpmpd_max(this_active,peer_active);
	if((r=rpmpd_send(pd,QCOM_SMD_RPM_ACTIVE_STATE,pd->hw->key,active))!=0)
		return r;
	sleep=rpmpd_max(this_sleep,peer_sleep);
	return rpmpd_send(pd,QCOM_SMD_RPM_SLEEP_STATE,pd->hw->key,sleep);
}

static int rpmpd_power_on(power_domain*domain){
	struct rpmpd*pd=domain?domain->private:NULL;
	int r;

	if(unlikely(!pd))return EINVAL;
	(void)mutex_lock(&rpmpd_lock);
	r=rpmpd_send_enable(pd,true);
	if(!r){
		pd->enabled=true;
		if(pd->corner)r=rpmpd_aggregate_corner(pd);
	}
	mutex_unlock(&rpmpd_lock);
	return r;
}

static int rpmpd_power_off(power_domain*domain){
	struct rpmpd*pd=domain?domain->private:NULL;
	int r;

	if(unlikely(!pd))return EINVAL;
	(void)mutex_lock(&rpmpd_lock);
	r=rpmpd_send_enable(pd,false);
	if(!r)pd->enabled=false;
	mutex_unlock(&rpmpd_lock);
	return r;
}

static int rpmpd_set_performance_state(power_domain*domain,uint32_t state){
	struct rpmpd*pd=domain?domain->private:NULL;
	int r=0;

	if(unlikely(!pd))return EINVAL;
	if(state>pd->desc->max_state)state=pd->desc->max_state;
	(void)mutex_lock(&rpmpd_lock);
	pd->corner=state;
	/* Floor votes take effect even while the rail is disabled. */
	if(pd->enabled||rpmpd_floor_key(pd))r=rpmpd_aggregate_corner(pd);
	mutex_unlock(&rpmpd_lock);
	return r;
}

static const power_domain_ops rpmpd_ops={
	.power_on=rpmpd_power_on,
	.power_off=rpmpd_power_off,
	.set_performance_state=rpmpd_set_performance_state,
};

static bool rpmpd_desc_valid(const struct rpmpd_desc*desc){
	if(!desc||!desc->hw||!desc->num_domains||
	   desc->num_domains>RPMPD_MAX_DOMAINS||!desc->max_state)return false;
	for(size_t i=0;i<desc->num_domains;i++){
		const struct rpmpd_hw*hw=&desc->hw[i];
		if(!hw->name||!*hw->name)return false;
		if(hw->peer>=0&&((size_t)hw->peer>=desc->num_domains||
		   (size_t)hw->peer==i))return false;
		if(hw->parent>=0&&((size_t)hw->parent>=desc->num_domains||
		   (size_t)hw->parent==i))return false;
	}
	return true;
}

static void rpmpd_reset(rpmpd_provider_data*data){
	if(unlikely(!data))return;
	if(data->rpm){
		qcom_smd_rpm_release_owner(data->rpm,data);
		qcom_smd_rpm_put(data->rpm);
	}
	memzero(data,sizeof(*data));
}

int rpmpd_core_probe(device*dev){
	rpmpd_provider_data*data;
	const struct rpmpd_desc*desc;
	fdt tree;
	int r;

	if(unlikely(!dev||!dev->data||!dev->of.match))RET(EINVAL);
	desc=dev->of.match->data;
	if(unlikely(!rpmpd_desc_valid(desc)))RET(EINVAL);
	data=dev->data;
	memzero(data,sizeof(*data));
	data->desc=desc;
	data->rpm=qcom_smd_rpm_get(dev);
	if(!data->rpm){
		r=errno;
		return r==ENODEV?EPROBE_DEFER:r;
	}
	for(size_t i=0;i<desc->num_domains;i++){
		const struct rpmpd_hw*hw=&desc->hw[i];
		if((r=qcom_smd_rpm_claim_key(data->rpm,hw->res_type,
		   hw->res_id,hw->key,data)))goto fail;
	}
	for(size_t i=0;i<desc->num_domains;i++){
		const struct rpmpd_hw*hw=&desc->hw[i];
		struct rpmpd*pd=&data->rpmpds[i];

		pd->hw=hw;
		pd->desc=desc;
		pd->dev=dev;
		pd->rpm=data->rpm;
		pd->corner=0;
		pd->enabled=false;
		pd->state_synced=__atomic_load_n(&rpmpd_boot_synced,
			__ATOMIC_ACQUIRE);
		pd->pd.id=(uint32_t)i;
		pd->pd.name=hw->name;
		pd->pd.ops=&rpmpd_ops;
		pd->pd.private=pd;
		data->domains[i]=&pd->pd;
	}
	for(size_t i=0;i<desc->num_domains;i++){
		struct rpmpd*pd=&data->rpmpds[i];
		pd->peer=pd->hw->peer>=0?&data->rpmpds[pd->hw->peer]:NULL;
		pd->parent=pd->hw->parent>=0?&data->rpmpds[pd->hw->parent]:NULL;
	}
	for(size_t i=0;i<desc->num_domains;i++){
		struct rpmpd*pd=&data->rpmpds[i];
		if(!pd->parent)continue;
		if((r=power_domain_add_parent(&pd->pd,&pd->parent->pd))!=0)goto fail;
	}
	data->provider=(power_domain_provider){
		.dev=dev,
		.domains=data->domains,
		.num_domains=(unsigned)desc->num_domains,
		.power_domain_cells=1,
		.xlate=power_domain_simple_xlate,
	};
	tree=of_node_get_fdt(&dev->of);
	if(tree&&dev->of.node>=0){
		data->provider.of_fdt=tree;
		data->provider.of_node=dev->of.node;
		data->provider.of_node_valid=true;
	}
	if((r=power_domain_provider_register(&data->provider))!=0)goto fail;
	(void)mutex_lock(&rpmpd_lock);
	data->next=rpmpd_providers;
	rpmpd_providers=data;
	mutex_unlock(&rpmpd_lock);
	dev_info(dev,"registered %zu Qualcomm RPM power domains",desc->num_domains);
	return 0;
fail:
	power_domain_provider_unregister(&data->provider);
	rpmpd_reset(data);
	return r;
}

static void rpmpd_sync_state(void){
	(void)mutex_lock(&rpmpd_lock);
	__atomic_store_n(&rpmpd_boot_synced,true,__ATOMIC_RELEASE);
	for(rpmpd_provider_data*data=rpmpd_providers;data;data=data->next)
		for(size_t i=0;i<data->desc->num_domains;i++){
			struct rpmpd*pd=&data->rpmpds[i];
			int r;

			if(pd->state_synced)continue;
			pd->state_synced=true;
			if(!pd->enabled)pd->corner=0;
			r=rpmpd_aggregate_corner(pd);
			if(r)log_warn("%s: RPM sync to state %u failed: %s",
				pd->pd.name,pd->corner,strerror(r));
		}
	mutex_unlock(&rpmpd_lock);
}
REGISTER_PROBE_INIT(rpmpd_sync_state);

/* Test-only lifecycle controls; production devices use the probe hooks. */
void qcom_rpmpd_test_boot_sync(bool synced){
	__atomic_store_n(&rpmpd_boot_synced,synced,__ATOMIC_RELEASE);
}

void qcom_rpmpd_test_sync_state(void){
	rpmpd_sync_state();
}

int rpmpd_core_remove(device*dev){
	rpmpd_provider_data*data=dev?dev->data:NULL;
	int r=0;

	if(unlikely(!data))return EINVAL;
	if(data->provider.registered)
		if((r=power_domain_provider_unregister(&data->provider))!=0)return r;
	(void)mutex_lock(&rpmpd_lock);
	for(rpmpd_provider_data**at=&rpmpd_providers;*at;at=&(*at)->next)
		if(*at==data){
			*at=data->next;
			break;
		}
	mutex_unlock(&rpmpd_lock);
	rpmpd_reset(data);
	return 0;
}
