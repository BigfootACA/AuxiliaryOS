/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm SMEM state registry, adapted from Linux mainline smem_state.c. */

#define TAG "qcom-smem-state"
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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/soc/qcom/smem-state.h>
#include<platform.h>

struct qcom_smem_state{
	qcom_smem_state*next;
	fdt tree;
	int node;
	qcom_smem_state_ops ops;
	void*private;
	unsigned references;
	unsigned active_updates;
	bool registered;
	bool orphan;
};

static spinlock smem_state_lock=spinlock_initiator;
static qcom_smem_state*smem_states;

static void*smem_state_error(int error){
	errno=error;
	return NULL;
}

static qcom_smem_state*smem_state_find_locked(fdt tree,int node){
	qcom_smem_state*state;
	for(state=smem_states;state;state=state->next)
		if(state->registered&&!state->orphan&&state->tree==tree&&state->node==node)return state;
	return NULL;
}

qcom_smem_state*qcom_smem_state_get(
	device*consumer,const char*name,unsigned*bit
){
	of_phandle_args args;
	qcom_smem_state*state;
	fdt tree;
	int index=0,r;
	if(unlikely(!consumer||!bit))return smem_state_error(EINVAL);
	if(unlikely(!(tree=of_node_get_fdt(&consumer->of))))
		return smem_state_error(ENODEV);
	if(name){
		index=fdt_stringlist_search(
			tree,consumer->of.node,"qcom,smem-state-names",name
		);
		if(index<0)return smem_state_error(ENOENT);
	}
	r=of_parse_phandle_with_args(
		&consumer->of,"qcom,smem-states","#qcom,smem-state-cells",index,&args
	);
	if(r!=0)
		return smem_state_error(r);
	if(args.args_count!=1||args.args[0]>=32U)
		return smem_state_error(EINVAL);
	spinlock_lock(&smem_state_lock);
	state=smem_state_find_locked(of_node_get_fdt(&args.node),args.node.node);
	if(!state)r=EPROBE_DEFER;
	else if(state->references==UINT_MAX)r=EOVERFLOW;
	else{
		state->references++;
		r=0;
	}
	spinlock_unlock(&smem_state_lock);
	if(r)return smem_state_error(r);
	*bit=args.args[0];
	errno=0;
	return state;
}

void qcom_smem_state_put(qcom_smem_state*state){
	bool release=false;
	if(!state)return;
	spinlock_lock(&smem_state_lock);
	if(state->references)state->references--;
	if(state->orphan&&!state->references&&!state->active_updates)release=true;
	spinlock_unlock(&smem_state_lock);
	if(release)free(state);
}

int qcom_smem_state_update_bits(
	qcom_smem_state*state,uint32_t mask,uint32_t value
){
	qcom_smem_state_ops ops;
	void*private;
	bool release=false;
	int r;
	if(unlikely(!state))return EINVAL;
	spinlock_lock(&smem_state_lock);
	if(state->orphan||!state->registered)r=ENXIO;
	else if(!state->ops.update_bits)r=ENOTSUP;
	else if(state->active_updates==UINT_MAX||state->references==UINT_MAX)
		r=EOVERFLOW;
	else{
		state->active_updates++;
		state->references++;
		ops=state->ops;
		private=state->private;
		r=0;
	}
	spinlock_unlock(&smem_state_lock);
	if(r)return r;
	r=ops.update_bits(private,mask,value);
	spinlock_lock(&smem_state_lock);
	state->active_updates--;
	state->references--;
	if(state->orphan&&!state->references&&!state->active_updates)release=true;
	spinlock_unlock(&smem_state_lock);
	if(release)free(state);
	return r;
}

qcom_smem_state*qcom_smem_state_register(
	const of_node*node,const qcom_smem_state_ops*ops,void*private
){
	qcom_smem_state*state;
	fdt tree;
	uint32_t cells;
	if(unlikely(!node||!ops||!(tree=of_node_get_fdt((of_node*)node))))
		return smem_state_error(EINVAL);
	if(of_read_u32((of_node*)node,"#qcom,smem-state-cells",&cells)!=0||cells!=1U)return smem_state_error(EINVAL);
	if(unlikely(!(state=zalloc(sizeof(*state)))))
		return smem_state_error(ENOMEM);
	state->tree=tree;
	state->node=node->node;
	state->ops=*ops;
	state->private=private;
	state->references=1;
	spinlock_lock(&smem_state_lock);
	if(smem_state_find_locked(tree,node->node)){
		spinlock_unlock(&smem_state_lock);
		free(state);
		return smem_state_error(EEXIST);
	}
	state->next=smem_states;
	smem_states=state;
	state->registered=true;
	spinlock_unlock(&smem_state_lock);
	errno=0;
	return state;
}

void qcom_smem_state_unregister(qcom_smem_state*state){
	qcom_smem_state**at;
	bool release;
	if(!state)return;
	spinlock_lock(&smem_state_lock);
	if(state->orphan||!state->registered){
		spinlock_unlock(&smem_state_lock);
		return;
	}
	for(at=&smem_states;*at&&*at!=state;at=&(*at)->next);
	if(*at)*at=state->next;
	state->next=NULL;
	state->registered=false;
	state->orphan=true;
	spinlock_unlock(&smem_state_lock);
	for(;;){
		spinlock_lock(&smem_state_lock);
		if(!state->active_updates)break;
		spinlock_unlock(&smem_state_lock);
		cpu_relax();
	}
	if(state->references)state->references--;
	release=!state->references;
	spinlock_unlock(&smem_state_lock);
	if(release)free(state);
}
