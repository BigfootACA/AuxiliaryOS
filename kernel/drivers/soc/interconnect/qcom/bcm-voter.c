/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm RPMh Bus Clock Manager voter, derived from Linux mainline.
 */

#define TAG "qcom-bcm-voter"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/driver.h>
#include<kernel/soc/qcom/rpmh.h>
#include<kernel/soc/qcom/icc-rpmh.h>
#include<kernel/soc/qcom/crm.h>

#define BCM_TCS_COMMIT BIT(30)
#define BCM_TCS_VALID BIT(29)
#define BCM_TCS_VOTE_MASK 0x3fffU
#define BCM_MAX_RPMH_BATCHES 8U

static bool qcom_icc_trace;

REGISTER_EARLY_CMDLINE(qcom_icc_trace){
	.key="qcom_icc_trace=",
	.type=cmd_cb_bool,
	.target.boolean=&qcom_icc_trace,
	.val_len=sizeof(qcom_icc_trace),
};

bool qcom_icc_trace_enabled(void){
	return qcom_icc_trace;
}

struct bcm_voter{
	device*dev;
	fdt tree;
	int node;
	mutex lock;
	qcom_icc_bcm**ws_bcms;
	size_t ws_count;
	size_t ws_capacity;
	bcm_voter*next;
	uint32_t tcs_wait;
	unsigned users;
	bool registered;
	bool removing;
	bool owned;
	const char*crm_name;
	qcom_crm_client*crm;
	unsigned crm_id,crm_states;
	bool crm_sw;
};

static spinlock voter_registry_lock=spinlock_initiator;
static bcm_voter*voters;

static uint64_t bcm_mul(uint64_t a,uint64_t b){
	if(a&&b>UINT64_MAX/a)return UINT64_MAX;
	return a*b;
}

static uint64_t bcm_div(uint64_t value,uint32_t divisor){
	if(!divisor)return UINT64_MAX;
	if(value&&value<divisor)return 1;
	return value/divisor;
}

static void bcm_aggregate_mask(qcom_icc_bcm*bcm){
	for(unsigned bucket=0;bucket<QCOM_ICC_NUM_BUCKETS;bucket++){
		bool perf=false;
		bcm->vote_x[bucket]=bcm->vote_y[bucket]=0;
		for(size_t i=0;i<bcm->num_nodes;i++){
			qcom_icc_node*node=bcm->nodes[i];
			if(node&&(node->sum_avg[bucket]||node->max_peak[bucket])){
				bcm->vote_y[bucket]=bcm->enable_mask;
				if(node->perf_mode[bucket])perf=true;
			}
		}
		if(perf)bcm->vote_y[bucket]|=bcm->perf_mode_mask;
	}
	if(bcm->keepalive){
		bcm->vote_x[QCOM_ICC_BUCKET_AMC]=bcm->enable_mask;
		bcm->vote_x[QCOM_ICC_BUCKET_WAKE]=bcm->enable_mask;
		bcm->vote_y[QCOM_ICC_BUCKET_AMC]=bcm->enable_mask;
		bcm->vote_y[QCOM_ICC_BUCKET_WAKE]=bcm->enable_mask;
	}
}

static int bcm_aggregate(qcom_icc_bcm*bcm){
	uint64_t average[QCOM_ICC_NUM_BUCKETS]={0};
	uint64_t peak[QCOM_ICC_NUM_BUCKETS]={0};
	uint64_t value;
	if(unlikely(!bcm->aux_data.unit||!bcm->aux_data.width))return EINVAL;
	for(unsigned bucket=0;bucket<QCOM_ICC_NUM_BUCKETS;bucket++){
		bool perf=false;
		for(size_t i=0;i<bcm->num_nodes;i++){
			qcom_icc_node*node=bcm->nodes[i];
			uint64_t divisor;
			if(unlikely(!node||!node->channels||!node->buswidth))return EINVAL;
			divisor=(uint64_t)node->buswidth*node->channels;
			value=bcm_div(bcm_mul(node->sum_avg[bucket],bcm->aux_data.width),(uint32_t)divisor);
			if(value>average[bucket])average[bucket]=value;
			value=bcm_div(bcm_mul(node->max_peak[bucket],bcm->aux_data.width),node->buswidth);
			if(value>peak[bucket])peak[bucket]=value;
			if(node->perf_mode[bucket])perf=true;
		}
		bcm->vote_x[bucket]=bcm_div(bcm_mul(average[bucket],bcm->vote_scale),bcm->aux_data.unit);
		bcm->vote_y[bucket]=bcm_div(bcm_mul(peak[bucket],bcm->vote_scale),bcm->aux_data.unit);
		if(perf)bcm->vote_y[bucket]|=bcm->perf_mode_mask;
	}
	if(bcm->keepalive&&!bcm->vote_x[QCOM_ICC_BUCKET_AMC]&&!bcm->vote_y[QCOM_ICC_BUCKET_AMC]){
		bcm->vote_x[QCOM_ICC_BUCKET_AMC]=1;
		bcm->vote_x[QCOM_ICC_BUCKET_WAKE]=1;
		bcm->vote_y[QCOM_ICC_BUCKET_AMC]=1;
		bcm->vote_y[QCOM_ICC_BUCKET_WAKE]=1;
	}
	return 0;
}

int qcom_bcm_calculate(qcom_icc_bcm*bcm){
	if(unlikely(!bcm||!bcm->initialized))return EINVAL;
	if(bcm->enable_mask){
		bcm_aggregate_mask(bcm);
		return 0;
	}
	return bcm_aggregate(bcm);
}

int qcom_icc_bcm_calculate(qcom_icc_bcm*bcm){
	return qcom_bcm_calculate(bcm);
}

static void bcm_sort(qcom_icc_bcm**bcms,size_t count){
	for(size_t i=1;i<count;i++){
		qcom_icc_bcm*value=bcms[i];
		size_t j=i;
		while(j&&bcms[j-1]->aux_data.vcd>value->aux_data.vcd){
			bcms[j]=bcms[j-1];
			j--;
		}
		bcms[j]=value;
	}
}

uint32_t qcom_bcm_command_data(qcom_icc_bcm*bcm,unsigned bucket,bool commit){
	uint64_t x=bcm->vote_x[bucket],y=bcm->vote_y[bucket];
	uint32_t data=commit?BCM_TCS_COMMIT:0;
	if(x||y)data|=BCM_TCS_VALID;
	if(x>BCM_TCS_VOTE_MASK)x=BCM_TCS_VOTE_MASK;
	if(y>BCM_TCS_VOTE_MASK)y=BCM_TCS_VOTE_MASK;
	return data|((uint32_t)x<<14)|(uint32_t)y;
}

static int voter_send_state(bcm_voter*voter,qcom_rpmh_state state,unsigned bucket,qcom_icc_bcm**bcms,size_t count){
	qcom_rpmh_command commands[QCOM_RPMH_MAX_PAYLOAD];
	size_t counts[BCM_MAX_RPMH_BATCHES];
	size_t start=0;
	int r=0;
	while(start<count){
		size_t batch=0,batches=0,end=start;
		while(end<count){
			size_t group_end=end+1;
			while(group_end<count&&bcms[group_end]->aux_data.vcd==bcms[end]->aux_data.vcd)group_end++;
			if(group_end-end>ARRAY_SIZE(commands))return EOVERFLOW;
			if(batch+group_end-end>ARRAY_SIZE(commands)||
			   batches>=ARRAY_SIZE(counts))break;
			for(size_t i=end;i<group_end;i++){
				bool commit=i+1==group_end;
				commands[batch++]=(qcom_rpmh_command){
					.address=bcms[i]->addr,
					.data=qcom_bcm_command_data(bcms[i],bucket,commit),
					.wait=commit&&!!(voter->tcs_wait&BIT(bucket)),
				};
			}
			counts[batches++]=group_end-end;
			end=group_end;
		}
		if(unlikely(!batch))return EOVERFLOW;
		if(state==QCOM_RPMH_ACTIVE_ONLY_STATE){
			size_t offset=0;

			for(size_t i=0;i<batches&&!r;i++){
				r=qcom_rpmh_write(voter->dev,state,commands+offset,counts[i]);
				offset+=counts[i];
			}
		}else{
			r=qcom_rpmh_write_batch(voter->dev,state,commands,counts,batches);
			if(!r)r=qcom_rpmh_flush(voter->dev);
		}
		if(r)return r;
		if(voter->owned&&qcom_icc_trace&&state==QCOM_RPMH_ACTIVE_ONLY_STATE)
			for(size_t i=0;i<batch;i++)dev_debug(voter->dev,"BCM active committed address %#x data %#x",commands[i].address,commands[i].data);
		start=end;
	}
	return 0;
}

static bool voter_ws_contains(bcm_voter*voter,qcom_icc_bcm*bcm,size_t*index){
	for(size_t i=0;i<voter->ws_count;i++)if(voter->ws_bcms[i]==bcm){
		if(index)*index=i;
		return true;
	}
	return false;
}

static int voter_ws_set(bcm_voter*voter,qcom_icc_bcm*bcm,bool needed){
	size_t index;
	qcom_icc_bcm**grown;
	if(voter_ws_contains(voter,bcm,&index)){
		if(!needed){
			voter->ws_count--;
			voter->ws_bcms[index]=voter->ws_bcms[voter->ws_count];
		}
		return 0;
	}
	if(!needed)return 0;
	if(voter->ws_count>=QCOM_ICC_MAX_BCMS)return EOVERFLOW;
	if(voter->ws_count==voter->ws_capacity){
		size_t capacity=voter->ws_capacity?voter->ws_capacity*2:8;
		if(capacity>QCOM_ICC_MAX_BCMS)capacity=QCOM_ICC_MAX_BCMS;
		grown=realloc(voter->ws_bcms,capacity*sizeof(*grown));
		if(!grown)return ENOMEM;
		voter->ws_bcms=grown;
		voter->ws_capacity=capacity;
	}
	voter->ws_bcms[voter->ws_count++]=bcm;
	return 0;
}

int qcom_icc_bcm_voter_commit(bcm_voter*voter,qcom_icc_bcm*const*input,size_t count){
	qcom_icc_bcm*active[QCOM_ICC_MAX_BCMS];
	size_t active_count=0;
	int r=0;
	if(unlikely(!voter||(!input&&count)))return EINVAL;
	if((r=mutex_lock(&voter->lock))!=0)return r;
	if(unlikely(!voter->registered||voter->removing)){
		r=ENODEV;
		goto done;
	}
	for(size_t i=0;i<count;i++){
		qcom_icc_bcm*bcm=input[i];
		bool duplicate=false;
		if(!bcm||bcm->voter!=voter)continue;
		for(size_t j=0;j<active_count;j++)if(active[j]==bcm){
			duplicate=true;
			break;
		}
		if(duplicate)continue;
		if(active_count>=ARRAY_SIZE(active)){
			r=EOVERFLOW;
			goto done;
		}
		if((r=qcom_bcm_calculate(bcm))!=0)goto done;
		active[active_count++]=bcm;
	}
	if(!active_count)goto done;
	if(voter->crm_name){
		if(!voter->crm){r=EPROBE_DEFER;goto done;}
		for(size_t i=0;i<active_count;i++){
			uint32_t votes[QCOM_CRM_MAX_STATES];
			for(unsigned state=0;state<voter->crm_states;state++)
				votes[state]=state<QCOM_ICC_NUM_BUCKETS?
					qcom_bcm_command_data(active[i],state,true)|BCM_TCS_VALID:
					BCM_TCS_COMMIT|BCM_TCS_VALID;
			if((r=qcom_crm_set_bw(voter->crm,active[i]->crm_node,votes,voter->crm_states)))goto done;
		}
		for(size_t i=0;i<active_count;i++)active[i]->dirty=false;
		goto done;
	}
	for(size_t i=0;i<active_count;i++){
		qcom_icc_bcm*bcm=active[i];
		bool needed=bcm->vote_x[QCOM_ICC_BUCKET_WAKE]!=
			bcm->vote_x[QCOM_ICC_BUCKET_SLEEP]||
			bcm->vote_y[QCOM_ICC_BUCKET_WAKE]!=
			bcm->vote_y[QCOM_ICC_BUCKET_SLEEP];
		if((r=voter_ws_set(voter,bcm,needed))!=0)goto done;
	}
	bcm_sort(active,active_count);
	if((r=qcom_rpmh_invalidate(voter->dev))!=0)goto done;
	r=voter_send_state(
		voter,QCOM_RPMH_ACTIVE_ONLY_STATE,QCOM_ICC_BUCKET_AMC,active,active_count
	);
	if(r)goto done;
	if(voter->ws_count){
		bcm_sort(voter->ws_bcms,voter->ws_count);
		r=voter_send_state(
			voter,QCOM_RPMH_WAKE_ONLY_STATE,QCOM_ICC_BUCKET_WAKE,voter->ws_bcms,voter->ws_count
		);
		if(r)goto done;
		r=voter_send_state(
			voter,QCOM_RPMH_SLEEP_STATE,QCOM_ICC_BUCKET_SLEEP,voter->ws_bcms,voter->ws_count
		);
		if(r)goto done;
	}
	for(size_t i=0;i<active_count;i++)active[i]->dirty=false;
	done:
	mutex_unlock(&voter->lock);
	return r;
}

static bcm_voter*bcm_voter_get(device*dev,const char*name,bool active){
	of_phandle_args args;
	bcm_voter*voter=NULL;
	bool overflow=false;
	fdt tree;
	int index=0,r;
	if(unlikely(!dev||(tree=of_node_get_fdt(&dev->of))==NULL))EPRET(EINVAL);
	if(name){
		index=fdt_stringlist_search(
			tree,dev->of.node,"qcom,bcm-voter-names",name
		);
		if(index<0)EPRET(ENOENT);
	}
	r=of_parse_phandle_with_fixed_args(
		&dev->of,"qcom,bcm-voters",0,index,&args
	);
	if((r==ENOENT||r==-FDT_ERR_NOTFOUND)&&of_is_compatible(&dev->of,"qcom,msm-bus-device")){
		if(!(voter=zalloc(sizeof(*voter))))EPRET(ENOMEM);
		voter->dev=dev,voter->tree=tree,voter->node=dev->of.node;
		voter->registered=true,voter->owned=true,voter->users=1;
		voter->tcs_wait=QCOM_ICC_TAG_ACTIVE_ONLY;
		mutex_init(&voter->lock,"bcm-voter");
		return voter;
	}
	if(r)EPRET(r);
	spinlock_lock(&voter_registry_lock);
	for(voter=voters;voter;voter=voter->next)
		if(voter->registered&&!voter->removing&&voter->tree==tree&&voter->node==args.node.node)break;
	if(voter&&voter->users==UINT_MAX){
		overflow=true;
		voter=NULL;
	}
	else if(voter)voter->users++;
	spinlock_unlock(&voter_registry_lock);
	if(!voter){
		if(!overflow)device_defer_supplier(dev,&args.node,"qcom,bcm-voters");
		EPRET(overflow?EOVERFLOW:EPROBE_DEFER);
	}
	if(!active&&qcom_rpmh_client_dormant(voter->dev)){
		qcom_icc_bcm_voter_put(voter);
		EPRET(EPROBE_DEFER);
	}
	if(voter->crm_name){
		r=mutex_lock(&voter->lock);
		if(!r){
			if(voter->crm_sw)r=ENOTSUP;
			else if(!voter->crm){
				voter->crm=qcom_crm_get(voter->dev,voter->crm_name,voter->crm_id);
				if(!voter->crm)r=errno?:EPROBE_DEFER;
			}
			mutex_unlock(&voter->lock);
		}
		if(r){qcom_icc_bcm_voter_put(voter);EPRET(r);}
	}
	errno=0;
	return voter;
}

bcm_voter*qcom_icc_bcm_voter_get(device*dev,const char*name){
	return bcm_voter_get(dev,name,false);
}

bcm_voter*qcom_icc_bcm_voter_get_active(device*dev,const char*name){
	return bcm_voter_get(dev,name,true);
}

void qcom_icc_bcm_voter_put(bcm_voter*voter){
	if(!voter)return;
	if(voter->owned){
		free(voter->ws_bcms);
		free(voter);
		return;
	}
	spinlock_lock(&voter_registry_lock);
	if(voter->users)voter->users--;
	spinlock_unlock(&voter_registry_lock);
}

static int bcm_voter_probe(device*dev){
	bcm_voter*voter;
	bcm_voter*it;
	uint32_t wait;
	int r;
	if(unlikely(!dev||(voter=dev->data)==NULL||!of_node_get_fdt(&dev->of)))return EINVAL;
	memzero(voter,sizeof(*voter));
	voter->tree=of_node_get_fdt(&dev->of);
	voter->dev=dev;
	voter->node=dev->of.node;
	mutex_init(&voter->lock,"bcm-voter");
	if(fdt_getprop(voter->tree,voter->node,"qcom,crm-name",NULL)){
		int length;
		uint32_t id,states;
		voter->crm_name=fdt_stringlist_get(voter->tree,voter->node,"qcom,crm-name",0,&length);
		if(!voter->crm_name||of_read_u32(&dev->of,"qcom,crm-client-idx",&id)||
			of_read_u32(&dev->of,"qcom,crm-pwr-states",&states)||
			!states||states>QCOM_CRM_MAX_STATES)return EINVAL;
		voter->crm_id=id;
		voter->crm_states=states;
		voter->crm_sw=of_read_bool(&dev->of,"qcom,crm-sw-client");
	}
	r=of_read_u32(&dev->of,"qcom,tcs-wait",&wait);
	if(!r)voter->tcs_wait=wait;
	else if(r==ENOENT||r==-FDT_ERR_NOTFOUND)
		voter->tcs_wait=QCOM_ICC_TAG_ACTIVE_ONLY;
	else return EINVAL;
	spinlock_lock(&voter_registry_lock);
	for(it=voters;it;it=it->next)
		if(it->tree==voter->tree&&it->node==voter->node)break;
	if(it){
		spinlock_unlock(&voter_registry_lock);
		return EEXIST;
	}
	voter->registered=true;
	voter->next=voters;
	voters=voter;
	spinlock_unlock(&voter_registry_lock);
	dev_info(dev,"Qualcomm BCM voter registered");
	return 0;
}

static int bcm_voter_remove(device*dev){
	bcm_voter*voter=dev?dev->data:NULL;
	bcm_voter**at;
	if(!voter)return EINVAL;
	spinlock_lock(&voter_registry_lock);
	for(at=&voters;*at&&*at!=voter;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&voter_registry_lock);
		return ENOENT;
	}
	if(voter->users){
		spinlock_unlock(&voter_registry_lock);
		return EBUSY;
	}
	voter->removing=true;
	*at=voter->next;
	voter->next=NULL;
	voter->registered=false;
	spinlock_unlock(&voter_registry_lock);
	free(voter->ws_bcms);
	voter->ws_bcms=NULL;
	voter->ws_count=0;
	voter->ws_capacity=0;
	qcom_crm_put(voter->crm);
	voter->crm=NULL;
	return 0;
}

static of_match bcm_voter_of_match[]={
	{.compatible="qcom,bcm-voter"},
	{NULL,NULL},
};

static driver bcm_voter_driver={
	.id="qcom-bcm-voter",
	.name="Qualcomm RPMh BCM Voter",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(bcm_voter),
	.of=bcm_voter_of_match,
	.probe=bcm_voter_probe,
	.remove=bcm_voter_remove,
};

REGISTER_DRIVER(bcm_voter_driver);
