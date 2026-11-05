/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm RPMh power domains, adapted from Linux rpmhpd.c.
 */

#define TAG "qcom-rpmhpd"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/power/power_domain.h>
#include<kernel/soc/qcom/rpmh.h>
#include<kernel/time/timer.h>
#include"qcom-rpmhpd-types.h"

#include"qcom-rpmhpd-resources.h"
#include"qcom-rpmhpd-automotive.h"
#include"qcom-rpmhpd-sdm-sdx.h"
#include"qcom-rpmhpd-sm.h"
#include"qcom-rpmhpd-qdu.h"
#include"qcom-rpmhpd-sc.h"
#include"qcom-rpmhpd-qcs-x1e.h"

typedef struct rpmhpd_provider_data{
	power_domain_provider provider;
	power_domain*domains[RPMHPD_MAX_DOMAINS];
	const struct rpmhpd_desc*desc;
}rpmhpd_provider_data;

static spinlock rpmhpd_lock=spinlock_initiator;

void qcom_rpmhpd_read_status(struct rpmhpd*pd,rpmhpd_status*status){
	spinlock_lock(&rpmhpd_lock);
	memzero(status,sizeof(*status));
	status->name=pd->pd.name,status->resource=pd->res_name;
	status->enabled=pd->enabled,status->synced=pd->state_synced;
	status->requested_corner=pd->enabled?pd->corner:0;
	status->active_corner=pd->active_corner;
	status->requested_level=pd->level[status->requested_corner];
	status->active_level=pd->level[status->active_corner];
	status->count=pd->vote_count;
	unsigned first=(pd->next_vote+RPMHPD_VOTE_HISTORY-pd->vote_count)%RPMHPD_VOTE_HISTORY;
	for(unsigned i=0;i<status->count;i++)
		status->history[i]=pd->votes[(first+i)%RPMHPD_VOTE_HISTORY];
	spinlock_unlock(&rpmhpd_lock);
}

static unsigned rpmhpd_max(unsigned first,unsigned second){
	return first>second?first:second;
}

static int rpmhpd_send_corner(struct rpmhpd*pd,qcom_rpmh_state state,unsigned corner,bool sync){
	qcom_rpmh_command command={
		.address=pd->addr,
		.data=corner,
		.wait=sync,
	};
	if(sync)
		return qcom_rpmh_write(pd->dev,state,&command,1);
	return qcom_rpmh_write_async(pd->dev,state,&command,1);
}

static void rpmhpd_active_sleep(struct rpmhpd*pd,unsigned corner,unsigned*active,unsigned*sleep){
	*active=corner;
	*sleep=pd->active_only?0U:corner;
}

static int rpmhpd_aggregate_corner(struct rpmhpd*pd,unsigned corner){
	struct rpmhpd*peer=pd->peer;
	unsigned active,sleep,this_active=0,this_sleep=0;
	unsigned peer_active=0,peer_sleep=0,peer_corner;
	int r;
	if(pd->state_synced)rpmhpd_active_sleep(pd,corner,&this_active,&this_sleep);
	else if(pd->level_count)
		this_active=this_sleep=(unsigned)pd->level_count-1U;
	if(peer&&!peer->state_synced&&peer->level_count)
		peer_active=peer_sleep=(unsigned)peer->level_count-1U;
	else if(peer&&peer->enabled){
		peer_corner=rpmhpd_max(peer->corner,peer->enable_corner);
		rpmhpd_active_sleep(peer,peer_corner,&peer_active,&peer_sleep);
	}
	active=rpmhpd_max(this_active,peer_active);
	if((r=rpmhpd_send_corner(pd,QCOM_RPMH_ACTIVE_ONLY_STATE,active,active>pd->active_corner))!=0)return r;
	pd->active_corner=active;
	pd->votes[pd->next_vote]=(rpmhpd_vote){
		.time_ms=timer_read_milliseconds(),
		.requested_corner=corner,.active_corner=active,
		.requested_level=pd->level[corner],.active_level=pd->level[active],
		.synced=pd->state_synced,
	};
	pd->next_vote=(pd->next_vote+1U)%RPMHPD_VOTE_HISTORY;
	if(pd->vote_count<RPMHPD_VOTE_HISTORY)pd->vote_count++;
	if(peer){
		peer->active_corner=active;
		if((r=rpmhpd_send_corner(pd,QCOM_RPMH_WAKE_ONLY_STATE,active,false))!=0)return r;
		sleep=rpmhpd_max(this_sleep,peer_sleep);
		return rpmhpd_send_corner(pd,QCOM_RPMH_SLEEP_STATE,sleep,false);
	}
	return 0;
}

static int rpmhpd_power_on(power_domain*domain){
	struct rpmhpd*pd=domain?domain->private:NULL;
	unsigned corner;
	int r;
	if(unlikely(!pd))return EINVAL;
	spinlock_lock(&rpmhpd_lock);
	corner=rpmhpd_max(pd->corner,pd->enable_corner);
	r=rpmhpd_aggregate_corner(pd,corner);
	if(!r)pd->enabled=true;
	spinlock_unlock(&rpmhpd_lock);
	return r;
}

static int rpmhpd_power_off(power_domain*domain){
	struct rpmhpd*pd=domain?domain->private:NULL;
	int r;
	if(unlikely(!pd))return EINVAL;
	spinlock_lock(&rpmhpd_lock);
	r=rpmhpd_aggregate_corner(pd,0);
	if(!r)pd->enabled=false;
	spinlock_unlock(&rpmhpd_lock);
	return r;
}

static int rpmhpd_set_performance_state(power_domain*domain,uint32_t level){
	struct rpmhpd*pd=domain?domain->private:NULL;
	unsigned corner;
	int r=0;
	if(unlikely(!pd||!pd->level_count))return EINVAL;
	spinlock_lock(&rpmhpd_lock);
	for(corner=0;corner<pd->level_count;corner++)
		if(pd->level[corner]&&level<=pd->level[corner])break;
	if(corner>=pd->level_count)corner=(unsigned)pd->level_count-1U;
	if(pd->enabled){
		corner=rpmhpd_max(corner,pd->enable_corner);
		r=rpmhpd_aggregate_corner(pd,corner);
	}
	if(!r)pd->corner=corner;
	spinlock_unlock(&rpmhpd_lock);
	return r;
}

static int rpmhpd_sync_state(power_domain*domain){
	struct rpmhpd*pd=domain?domain->private:NULL;
	int r=0;
	if(!pd)return EINVAL;
	spinlock_lock(&rpmhpd_lock);
	pd->state_synced=true;
	if(pd->enabled)r=rpmhpd_aggregate_corner(pd,rpmhpd_max(pd->corner,pd->enable_corner));
	else if(pd->active_corner)r=rpmhpd_aggregate_corner(pd,0);
	if(r)pd->state_synced=false;
	spinlock_unlock(&rpmhpd_lock);
	return r;
}

static const power_domain_ops rpmhpd_ops={
	.power_on=rpmhpd_power_on,
	.power_off=rpmhpd_power_off,
	.set_performance_state=rpmhpd_set_performance_state,
	.sync_state=rpmhpd_sync_state,
};

static uint16_t rpmhpd_read_le16(const uint8_t*data){
	return (uint16_t)data[0]|(uint16_t)((uint16_t)data[1]<<8);
}

static int rpmhpd_update_level_mapping(struct rpmhpd*pd){
	const void*aux;
	const uint8_t*bytes;
	size_t length,count;
	int r;
	if((r=qcom_cmd_db_read_aux_data(pd->res_name,&aux,&length))!=0)return r;
	if(!aux||length<2U||(length&1U))return EINVAL;
	count=length/2U;
	if(count>RPMH_ARC_MAX_LEVELS)return E2BIG;
	memzero(pd->level,sizeof(pd->level));
	pd->enable_corner=0;
	bytes=aux;
	for(size_t i=0;i<count;i++){
		uint16_t level=rpmhpd_read_le16(bytes+i*2U);
		if(level==RPMH_REGULATOR_LEVEL_RETENTION)
			continue;
		pd->level[i]=level;
		if(!pd->enable_corner&&level)pd->enable_corner=(unsigned)i;
		if(i&&level==0){
			count=i;
			break;
		}
	}
	if(!count||!pd->level[pd->enable_corner])return EINVAL;
	pd->level_count=count;
	return 0;
}

static void rpmhpd_reset_domains(rpmhpd_provider_data*data){
	const struct rpmhpd_desc*desc=data?data->desc:NULL;
	if(!desc)return;
	for(unsigned id=0;id<desc->num_pds;id++){
		struct rpmhpd*pd=desc->rpmhpds[id];
		if(!pd)continue;
		qcom_rpmhpd_bus_unregister(pd);
		pd->dev=NULL;
		pd->addr=0;
		pd->corner=0;
		pd->active_corner=0;
		pd->enable_corner=0;
		pd->level_count=0;
		pd->enabled=false;
		pd->state_synced=false;
		pd->vote_count=pd->next_vote=0;
		memzero(pd->votes,sizeof(pd->votes));
		memzero(pd->level,sizeof(pd->level));
		pd->pd.provider=NULL;
		pd->pd.parent=NULL;
		memzero(pd->pd.additional_parents,sizeof(pd->pd.additional_parents));
		pd->pd.num_additional_parents=0;
		pd->pd.use_count=0;
		pd->pd.performance_state=0;
		pd->pd.powered=false;
		data->domains[id]=NULL;
	}
}

static int rpmhpd_release(rpmhpd_provider_data*data){
	int r;
	if(unlikely(!data))return EINVAL;
	if(data->provider.registered&&(r=power_domain_provider_unregister(&data->provider))!=0)return r;
	rpmhpd_reset_domains(data);
	memzero(&data->provider,sizeof(data->provider));
	data->desc=NULL;
	return 0;
}

static int rpmhpd_probe(device*dev){
	rpmhpd_provider_data*data;
	const struct rpmhpd_desc*desc;
	qcom_cmd_db_hw_type type;
	bool invalid;
	int r;
	if(unlikely(!dev))RET(EINVAL);
	data=dev->data;
	if(unlikely(!data||!dev->of.match))RET(EINVAL);
	desc=dev->of.match->data;
	invalid=!desc||!desc->rpmhpds||!desc->num_pds||desc->num_pds>RPMHPD_MAX_DOMAINS;
	if(unlikely(invalid))RET(EINVAL);
	memzero(data,sizeof(*data));
	data->desc=desc;
	for(unsigned id=0;id<desc->num_pds;id++)
		if(desc->rpmhpds[id]&&desc->rpmhpds[id]->dev&&desc->rpmhpds[id]->dev!=dev)return EBUSY;
	for(unsigned id=0;id<desc->num_pds;id++){
		struct rpmhpd*pd=desc->rpmhpds[id];
		if(!pd)continue;
		pd->dev=dev;
		pd->corner=0;
		pd->active_corner=0;
		pd->enabled=false;
		/*
		 * As Linux until sync_state: a rail holds its highest level until boot
		 * consumers bind, as the first vote replaces the bootloader's and the
		 * firmware's display and clocks still run at its rates.
		 */
		pd->state_synced=false;
		pd->pd.id=id;
		pd->pd.ops=&rpmhpd_ops;
		pd->pd.private=pd;
		pd->pd.powered=false;
		pd->pd.use_count=0;
		pd->pd.parent=NULL;
		pd->pd.num_additional_parents=0;
		if((r=qcom_cmd_db_read_addr(pd->res_name,&pd->addr))!=0)goto fail;
		if((r=qcom_cmd_db_read_slave_id(pd->res_name,&type))!=0)goto fail;
		if(type!=QCOM_CMD_DB_HW_ARC){
			r=EINVAL;
			goto fail;
		}
		if((r=rpmhpd_update_level_mapping(pd))!=0)goto fail;
		data->domains[id]=&pd->pd;
		if((r=qcom_rpmhpd_bus_register(dev,pd))!=0)goto fail;
	}
	for(unsigned id=0;id<desc->num_pds;id++){
		struct rpmhpd*pd=desc->rpmhpds[id];
		if(pd&&pd->parent&&(r=power_domain_add_parent(&pd->pd,pd->parent))!=0)goto fail;
	}
	data->provider=(power_domain_provider){
		.dev=dev,
		.domains=data->domains,
		.num_domains=(unsigned)desc->num_pds,
		.power_domain_cells=1,
		.xlate=power_domain_simple_xlate,
	};
	if((r=power_domain_provider_register(&data->provider))!=0)goto fail;
	dev_info(dev,"registered %zu Qualcomm RPMh power domains",desc->num_pds);
	return 0;
fail:
	rpmhpd_reset_domains(data);
	return r;
}

/* Test-only lifecycle controls; production devices use the driver hooks. */
extern void power_domain_test_boot_sync(bool synced);
extern void power_domain_test_sync_state(void);
void qcom_rpmhpd_test_boot_sync(bool synced){
	power_domain_test_boot_sync(synced);
}

void qcom_rpmhpd_test_sync_state(void){
	power_domain_test_boot_sync(true);
	power_domain_test_sync_state();
}

static int rpmhpd_remove(device*dev){
	rpmhpd_provider_data*data=dev?dev->data:NULL;
	if(data)return rpmhpd_release(data);
	return EINVAL;
}

static const of_match rpmhpd_of_match[]={
	{"qcom,eliza-rpmhpd",&eliza_desc},
	{"qcom,glymur-rpmhpd",&glymur_desc},
	{"qcom,hawi-rpmhpd",&hawi_desc},
	{"qcom,kaanapali-rpmhpd",&kaanapali_desc},
	{"qcom,milos-rpmhpd",&milos_desc},
	{"qcom,nord-rpmhpd",&nord_desc},
	{"qcom,qcs615-rpmhpd",&qcs615_desc},
	{"qcom,qcs8300-rpmhpd",&qcs8300_desc},
	{"qcom,qdu1000-rpmhpd",&qdu1000_desc},
	{"qcom,sa8155p-rpmhpd",&sa8155p_desc},
	{"qcom,sa8540p-rpmhpd",&sa8540p_desc},
	{"qcom,sa8775p-rpmhpd",&sa8775p_desc},
	{"qcom,sar2130p-rpmhpd",&sar2130p_desc},
	{"qcom,sc7180-rpmhpd",&sc7180_desc},
	{"qcom,sc7280-rpmhpd",&sc7280_desc},
	{"qcom,sc8180x-rpmhpd",&sc8180x_desc},
	{"qcom,sc8280xp-rpmhpd",&sc8280xp_desc},
	{"qcom,sdm670-rpmhpd",&sdm670_desc},
	{"qcom,sdm845-rpmhpd",&sdm845_desc},
	{"qcom,sdx55-rpmhpd",&sdx55_desc},
	{"qcom,sdx65-rpmhpd",&sdx65_desc},
	{"qcom,sdx75-rpmhpd",&sdx75_desc},
	{"qcom,sm4450-rpmhpd",&sm4450_desc},
	{"qcom,sm6350-rpmhpd",&sm6350_desc},
	{"qcom,sm7150-rpmhpd",&sm7150_desc},
	{"qcom,sm8150-rpmhpd",&sm8150_desc},
	{"qcom,sm8250-rpmhpd",&sm8250_desc},
	{"qcom,sm8350-rpmhpd",&sm8350_desc},
	{"qcom,sm8450-rpmhpd",&sm8450_desc},
	{"qcom,sm8550-rpmhpd",&sm8550_desc},
	{"qcom,sm8650-rpmhpd",&sm8650_desc},
	{"qcom,sm8750-rpmhpd",&sm8750_desc},
	{"qcom,x1e80100-rpmhpd",&x1e80100_desc},
	{NULL,NULL},
};

extern const struct driver_acpi_ops qcom_rpmhpd_acpi;

driver rpmhpd_driver={
	.acpi=&qcom_rpmhpd_acpi,
	.id="qcom-rpmhpd",
	.name="Qualcomm RPMh power domains",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rpmhpd_provider_data),
	.probe=rpmhpd_probe,
	.remove=rpmhpd_remove,
	.of=(of_match*)rpmhpd_of_match,
};

REGISTER_DRIVER(rpmhpd_driver);
