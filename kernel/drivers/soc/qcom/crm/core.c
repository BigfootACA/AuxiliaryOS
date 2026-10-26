// SPDX-License-Identifier: GPL-2.0-only
/* Copyright (c) 2023-2024, Qualcomm Innovation Center, Inc. */
#define TAG "qcom-crm"
#include "internal.h"

const struct qcom_crm_layout qcom_crm_pcie_v2={
	.drv_stride=0x1000,.busy=0x370,.update=0x374,
	.perf=0,.bw=0xb0,.resource_stride=0x2c,.channel_stride=0x14,
};

static spinlock registry_lock=spinlock_initiator;
static struct qcom_crm*providers;

static int wait_channel(struct qcom_crm*crm,unsigned drv,unsigned channel){
	unsigned offset=drv*crm->layout->drv_stride+crm->layout->busy;
	for(unsigned i=0;i<100;i++){
		if(crm->io.read(crm->io.data,false,offset)&BIT(channel))return 0;
		usleep(100);
	}
	return ETIMEDOUT;
}

static int flush(struct qcom_crm*crm,unsigned id){
	const struct qcom_crm_layout*layout=crm->layout;
	struct qcom_crm_drv*drv=&crm->drvs[id];
	unsigned base=id*layout->drv_stride;
	uint32_t update;
	unsigned channel;
	int r;
	if(drv->pending){
		if((r=wait_channel(crm,id,drv->channel)))return r;
		drv->pending=false;
	}
	update=crm->io.read(crm->io.data,false,base+layout->update);
	if(update&~3U||update==3)return EBUSY;
	channel=update&1U?1:0;
	for(unsigned type=0;type<2;type++){
		unsigned resources=type?crm->num_bw:crm->num_perf;
		uint32_t*cache=type?drv->bw:drv->perf;
		for(unsigned resource=0;resource<resources;resource++)
			for(unsigned state=0;state<crm->num_states;state++){
				unsigned offset=base+(type?layout->bw:layout->perf)+
					resource*layout->resource_stride+channel*layout->channel_stride+state*4U;
				crm->io.write(crm->io.data,offset,cache[resource*crm->num_states+state]);
			}
	}
	mem_barrier();
	drv->channel=channel;
	drv->pending=true;
	drv->touched=true;
	crm->io.write(crm->io.data,base+layout->update,BIT(channel));
	r=wait_channel(crm,id,channel);
	if(!r)drv->pending=false;
	return r;
}

int qcom_crm_vote(struct qcom_crm*crm,unsigned id,bool perf,unsigned resource,
	const uint32_t*votes,unsigned count){
	uint32_t previous[QCOM_CRM_MAX_STATES];
	struct qcom_crm_drv*drv;
	uint32_t*cache;
	uintn_t flags;
	int r;
	if(!crm||!votes||id>=crm->num_hw||!crm->drvs[id].available||
		!count||count>crm->num_states||resource>=(perf?crm->num_perf:crm->num_bw))return EINVAL;
	if(perf)for(unsigned i=0;i<count;i++)if(votes[i]>7)return ERANGE;
	drv=&crm->drvs[id];
	flags=spinlock_lock_irqsave(&drv->lock);
	cache=(perf?drv->perf:drv->bw)+resource*crm->num_states;
	memcpy(previous,cache,count*sizeof(*cache));
	memcpy(cache,votes,count*sizeof(*cache));
	r=flush(crm,id);
	if(r)memcpy(cache,previous,count*sizeof(*cache));
	spinlock_unlock_irqrestore(&drv->lock,flags);
	return r;
}

int qcom_crm_perf(struct qcom_crm*crm,unsigned drv,unsigned resource,unsigned level){
	uint32_t votes[2]={level,level};
	return qcom_crm_vote(crm,drv,true,resource,votes,ARRAY_SIZE(votes));
}

bool qcom_crm_pending(struct qcom_crm*crm,unsigned id){
	bool pending;
	uintn_t flags;
	if(id>=crm->num_hw||!crm->drvs[id].available)return false;
	flags=spinlock_lock_irqsave(&crm->drvs[id].lock);
	pending=crm->drvs[id].pending;
	spinlock_unlock_irqrestore(&crm->drvs[id].lock,flags);
	return pending;
}

int qcom_crm_quiesce(struct qcom_crm*crm){
	for(unsigned i=0;i<crm->num_hw;i++){
		struct qcom_crm_drv*drv=&crm->drvs[i];
		uintn_t flags;
		int r=0;
		if(!drv->available)continue;
		flags=spinlock_lock_irqsave(&drv->lock);
		if(drv->touched){
			memzero(drv->perf,crm->num_perf*crm->num_states*sizeof(*drv->perf));
			for(unsigned j=0;j<crm->num_bw*crm->num_states;j++)drv->bw[j]=BIT(30)|BIT(29);
			r=flush(crm,i);
			if(!r)drv->touched=false;
		}
		spinlock_unlock_irqrestore(&drv->lock,flags);
		if(r)return r;
	}
	return 0;
}

int qcom_crm_set_bw(qcom_crm_client*client,unsigned node,const uint32_t*votes,unsigned count){
	if(!client)return EINVAL;
	return qcom_crm_vote(client->crm,client->drv,false,node,votes,count);
}

int qcom_crm_init(struct qcom_crm*crm,uint32_t mask){
	uint32_t config;
	unsigned last;
	if(!crm||!crm->dev||!crm->layout||!crm->io.read||!crm->io.write||crm->common_size<16)return EINVAL;
	if(!crm->io.read(crm->io.data,true,0xc))return ENODEV;
	config=crm->io.read(crm->io.data,true,4);
	crm->num_hw=(config>>16)&15;
	crm->num_perf=(config>>8)&15;
	crm->num_bw=(config>>27)&31;
	crm->num_states=config&15;
	if(!crm->num_hw||crm->num_hw>QCOM_CRM_MAX_DRVS||!mask||
		mask>>crm->num_hw||((config>>4)&15)!=2||!crm->num_perf||
		crm->num_states<2||crm->num_states>QCOM_CRM_MAX_STATES)return EINVAL;
	last=(crm->num_hw-1)*crm->layout->drv_stride+crm->layout->update+4;
	if(last>crm->base_size)return EFAULT;
	for(unsigned type=0;type<2;type++){
		unsigned count=type?crm->num_bw:crm->num_perf;
		if(!count)continue;
		last=(type?crm->layout->bw:crm->layout->perf)+
			(count-1)*crm->layout->resource_stride+crm->layout->channel_stride+crm->num_states*4;
		if(last>(type?crm->layout->busy:crm->layout->bw))return EFAULT;
		last+=(crm->num_hw-1)*crm->layout->drv_stride;
		if(last>crm->base_size)return EFAULT;
	}
	for(unsigned i=0;i<crm->num_hw;i++){
		struct qcom_crm_drv*drv=&crm->drvs[i];
		if(!(mask&BIT(i)))continue;
		spinlock_init(&drv->lock);
		drv->perf=zalloc(crm->num_perf*crm->num_states*sizeof(uint32_t));
		drv->bw=zalloc(MAX(crm->num_bw,1U)*crm->num_states*sizeof(uint32_t));
		if(!drv->perf||!drv->bw){
			qcom_crm_destroy(crm);
			return ENOMEM;
		}
		drv->available=true;
	}
	return 0;
}

void qcom_crm_destroy(struct qcom_crm*crm){
	for(unsigned i=0;i<QCOM_CRM_MAX_DRVS;i++){
		free(crm->drvs[i].perf);
		free(crm->drvs[i].bw);
		crm->drvs[i].perf=crm->drvs[i].bw=NULL;
		crm->drvs[i].available=false;
	}
}

int qcom_crm_publish(struct qcom_crm*crm){
	struct qcom_crm*at;
	if(!crm||!crm->name[0])return EINVAL;
	spinlock_lock(&registry_lock);
	for(at=providers;at;at=at->next)
		if(of_node_get_fdt(&at->dev->of)==of_node_get_fdt(&crm->dev->of)&&!strcmp(at->name,crm->name))break;
	if(!at){
		crm->next=providers;
		providers=crm;
		crm->registered=true;
	}
	spinlock_unlock(&registry_lock);
	return at?EEXIST:0;
}

int qcom_crm_unpublish(struct qcom_crm*crm){
	struct qcom_crm**at;
	int r=0;
	spinlock_lock(&registry_lock);
	crm->draining=true;
	if(crm->users)r=EBUSY;
	else{
		for(at=&providers;*at&&*at!=crm;at=&(*at)->next);
		if(*at)*at=crm->next;
		crm->registered=false;
		crm->next=NULL;
	}
	spinlock_unlock(&registry_lock);
	return r;
}

qcom_crm_client*qcom_crm_get(device*consumer,const char*name,unsigned drv){
	struct qcom_crm*crm;
	qcom_crm_client*client;
	fdt tree=consumer?of_node_get_fdt(&consumer->of):NULL;
	int r=EPROBE_DEFER;
	if(!tree||!name||drv>=QCOM_CRM_MAX_DRVS)EPRET(EINVAL);
	client=zalloc(sizeof(*client));
	if(!client)EPRET(ENOMEM);
	spinlock_lock(&registry_lock);
	for(crm=providers;crm;crm=crm->next)
		if(!strcmp(crm->name,name)&&tree==of_node_get_fdt(&crm->dev->of))break;
	if(crm&&crm->registered&&!crm->draining&&crm->dev->status==DEVICE_STARTED&&
		!crm->dev->remove_pending&&!crm->dev->unregistering){
		if(drv>=crm->num_hw||!crm->drvs[drv].available)r=EINVAL;
		else if(crm->users==UINT_MAX)r=EOVERFLOW;
		else{
			crm->users++;
			client->crm=crm;
			client->drv=drv;
			r=0;
		}
	}
	spinlock_unlock(&registry_lock);
	if(r){free(client);EPRET(r);}
	errno=0;
	return client;
}

void qcom_crm_put(qcom_crm_client*client){
	if(!client)return;
	spinlock_lock(&registry_lock);
	assert(client->crm->users);
	client->crm->users--;
	spinlock_unlock(&registry_lock);
	free(client);
}
