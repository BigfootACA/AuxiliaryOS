/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Generic device-tree power-domain framework.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/power/power_domain.h>

#define POWER_DOMAIN_MAX_DEPTH 16U

static mutex power_domain_lock=mutex_initiator("power-domains");
static power_domain_provider*power_domain_providers;
static power_domain_handle*power_domain_handles;
static bool boot_synced;

static int domain_release_parents_locked(power_domain *domain);
static int domain_restore_parents_locked(power_domain *domain);

int power_domain_add_parent(power_domain*domain,power_domain*parent){
	unsigned i;
	int r=0;
	if(unlikely(!domain||!parent||domain==parent))return EINVAL;
	(void)mutex_lock_uninterruptible(&power_domain_lock);
	if (domain->use_count || domain->parents_held || domain->parents_pinned ||
	    domain->performance_state)
		r = EBUSY;
	else if(domain->parent==parent)r=0;
	else{
		for(i=0;i<domain->num_additional_parents;i++)
			if(domain->additional_parents[i]==parent)break;
		if(i<domain->num_additional_parents)r=0;
		else if(!domain->parent)domain->parent=parent;
		else if(domain->num_additional_parents>=POWER_DOMAIN_MAX_PARENTS-1U)
			r=E2BIG;
		else domain->additional_parents[domain->num_additional_parents++]=parent;
	}
	mutex_unlock(&power_domain_lock);
	return r;
}

power_domain*power_domain_simple_xlate(power_domain_provider*provider,const uint32_t*args,unsigned count){
	unsigned id=0;
	if(unlikely(!provider||count!=provider->power_domain_cells))return NULL;
	if(count)id=args[0];
	return id<provider->num_domains?provider->domains[id]:NULL;
}

int power_domain_provider_register(power_domain_provider*provider){
	power_domain_provider*it;
	unsigned i;
	if(unlikely(!provider||!provider->dev||!provider->domains||!provider->num_domains||provider->power_domain_cells>OF_MAX_PHANDLE_ARGS))
		RET(EINVAL);
	if(unlikely(provider->of_node_valid&&(!provider->of_fdt||provider->of_node<0||!fdt_get_name((fdt)provider->of_fdt,provider->of_node,NULL))))
		RET(EINVAL);
	(void)mutex_lock_uninterruptible(&power_domain_lock);
	for(it=power_domain_providers;it;it=it->next){
		if(it==provider)break;
		if(provider->of_node_valid||it->of_node_valid){
				if(provider->of_node_valid&&it->of_node_valid&&provider->of_fdt==it->of_fdt&&provider->of_node==it->of_node)break;
		}else if(it->dev==provider->dev)break;
	}
	if(it){
		mutex_unlock(&power_domain_lock);
		RET(EEXIST);
	}
	for(i=0;i<provider->num_domains;i++){
		power_domain*domain=provider->domains[i];
		if(!domain)continue;
		if(domain->provider&&domain->provider!=provider){
			mutex_unlock(&power_domain_lock);
			RET(EBUSY);
		}
	}
	for(i=0;i<provider->num_domains;i++)
		if(provider->domains[i]){
			provider->domains[i]->provider=provider;
			provider->domains[i]->state_synced=false;
		}
	for (i = 0; i < provider->num_domains; i++) {
		power_domain *domain = provider->domains[i];
		int r;

		if (!domain || !domain->parents_pinned)
			continue;
		r = domain_restore_parents_locked(domain);
		if (r) {
			unsigned int j;

			for (j = 0; j <= i; j++) {
				power_domain *restore = provider->domains[j];
				int rr;

				if (!restore || !restore->parents_pinned)
					continue;
				rr = domain_release_parents_locked(restore);
				if (rr)
					r = rr;
			}
			mutex_unlock(&power_domain_lock);
			return r;
		}
	}
	/* Firmware-enabled domains may carry live hardware such as a boot display. */
	for (i = 0; i < provider->num_domains; i++) {
		power_domain *domain = provider->domains[i];

		if (domain && domain->powered && !domain->use_count)
			domain->boot_hold = true;
	}
	provider->next=power_domain_providers;
	power_domain_providers=provider;
	provider->registered=true;
	mutex_unlock(&power_domain_lock);
	return 0;
}

int power_domain_provider_unregister(power_domain_provider*provider){
	power_domain_provider**at;
	power_domain_provider*other;
	power_domain_handle*handle;
	unsigned i,j;
	if(unlikely(!provider))RET(EINVAL);
	(void)mutex_lock_uninterruptible(&power_domain_lock);
	for(handle=power_domain_handles;handle;handle=handle->next)
		if(handle->domain&&handle->domain->provider==provider)break;
	if(handle){
		mutex_unlock(&power_domain_lock);
		RET(EBUSY);
	}
	for(at=&power_domain_providers;*at&&*at!=provider;at=&(*at)->next);
	if(!*at){
		mutex_unlock(&power_domain_lock);
		RET(ENOENT);
	}
	for(i=0;i<provider->num_domains;i++)
		if(provider->domains[i]&&provider->domains[i]->use_count){
			mutex_unlock(&power_domain_lock);
			RET(EBUSY);
		}
	for(other=power_domain_providers;other;other=other->next){
		if(other==provider)continue;
		for(i=0;i<other->num_domains;i++){
			power_domain*domain=other->domains[i];
			if(!domain)continue;
			if(domain->parent&&domain->parent->provider==provider){
				mutex_unlock(&power_domain_lock);
				RET(EBUSY);
			}
			for(j=0;j<domain->num_additional_parents;j++)
				if(domain->additional_parents[j]&&domain->additional_parents[j]->provider==provider)break;
			if(j<domain->num_additional_parents){
				mutex_unlock(&power_domain_lock);
				RET(EBUSY);
			}
		}
	}
	for (i = 0; i < provider->num_domains; i++) {
		power_domain *domain = provider->domains[i];
		int r;

		if (!domain || !domain->parents_held)
			continue;
		r = domain_release_parents_locked(domain);
		if (r) {
			unsigned int k;

			for (k = 0; k <= i; k++) {
				power_domain *restore = provider->domains[k];

				if (restore && restore->parents_pinned) {
					int rr = domain_restore_parents_locked(restore);

					if (rr)
						r = rr;
				}
			}
			mutex_unlock(&power_domain_lock);
			return r;
		}
	}
	*at=provider->next;
	provider->next=NULL;
	provider->registered=false;
	for(i=0;i<provider->num_domains;i++)
		if (provider->domains[i])
			provider->domains[i]->provider = NULL;
	mutex_unlock(&power_domain_lock);
	return 0;
}

static power_domain_provider*find_provider_node_locked(fdt tree,int node,device*dev){
	power_domain_provider*provider;
	for(provider=power_domain_providers;provider;provider=provider->next){
		bool node_match=provider->of_node_valid&&provider->of_fdt==tree&&provider->of_node==node;
		bool device_match=!provider->of_node_valid&&provider->dev==dev;
		if(provider->registered&&(node_match||device_match))return provider;
	}
	return NULL;
}

static power_domain_handle*get_index_internal(device*consumer,unsigned index,bool optional){
	power_domain_provider*provider;
	power_domain_handle*handle;
	power_domain*domain;
	of_phandle_args args;
	device*provider_dev;
	int r;
	if(unlikely(!consumer||index>INT_MAX))EPRET(EINVAL);
	r=of_parse_phandle_with_args(
		&consumer->of,"power-domains","#power-domain-cells",(int)index,&args
	);
	if(r){
		if(optional&&(r==ENOENT||r==ENODEV)){
			errno=0;
			return NULL;
		}
		EPRET(r);
	}
	provider_dev=device_find_by_node(of_node_get_fdt(&args.node),args.node.node);
	if(unlikely(!(handle=zalloc(sizeof(*handle)))))EPRET(ENOMEM);
	(void)mutex_lock_uninterruptible(&power_domain_lock);
	provider=find_provider_node_locked(of_node_get_fdt(&args.node),args.node.node,provider_dev);
	if (!provider || !provider->dev || provider->dev->remove_pending ||
	    (provider->dev->status != DEVICE_STARTED &&
	     provider->dev->status != DEVICE_PROBING))
		r = EPROBE_DEFER;
	else{
		if(provider->xlate)
			domain=provider->xlate(provider,args.args,(unsigned)args.args_count);
		else domain=power_domain_simple_xlate(provider,args.args,(unsigned)args.args_count);
		r=!domain||domain->provider!=provider?ERANGE:0;
	}
	if(!r){
		handle->domain=domain;
		handle->consumer=consumer;
		handle->next=power_domain_handles;
		power_domain_handles=handle;
	}
	mutex_unlock(&power_domain_lock);
	if(r){
		if(r==EPROBE_DEFER)device_defer_supplier(consumer,&args.node,"power-domains");
		free(handle);
		EPRET(r);
	}
	errno=0;
	return handle;
}

power_domain_handle*power_domain_get_index(device*consumer,unsigned index){
	return get_index_internal(consumer,index,false);
}

static int domain_name_index(device*consumer,const char*name,unsigned*out){
	fdt tree;
	int index;
	if(unlikely(!consumer||!name||!*name||!out))return EINVAL;
	if(unlikely(!(tree=of_node_get_fdt(&consumer->of))))return ENODEV;
	index=fdt_stringlist_search(tree,consumer->of.node,"power-domain-names",name);
	if(index<0)return ENOENT;
	*out=(unsigned)index;
	return 0;
}

power_domain_handle*power_domain_get(device*consumer,const char*name){
	unsigned index;
	int r=domain_name_index(consumer,name,&index);
	if(r){
		SETERR(r);
		return NULL;
	}
	return get_index_internal(consumer,index,false);
}

power_domain_handle*power_domain_get_optional(device*consumer,const char*name){
	unsigned index;
	int r=domain_name_index(consumer,name,&index);
	if(r==ENOENT){
		errno=0;
		return NULL;
	}
	if(r){
		SETERR(r);
		return NULL;
	}
	return get_index_internal(consumer,index,true);
}

static unsigned domain_parent_count(power_domain*domain){
	return (domain->parent?1U:0U)+domain->num_additional_parents;
}

static power_domain*domain_parent_at(power_domain*domain,unsigned index){
	if(domain->parent){
		if(!index)return domain->parent;
		index--;
	}
	return index<domain->num_additional_parents?domain->additional_parents[index]:NULL;
}

static int domain_on_locked(power_domain *domain, power_domain **stack,
			    unsigned int depth);

static int domain_off_locked(power_domain *domain, power_domain **stack,
			     unsigned int depth)
{
	unsigned int i, held;
	int r, restore = 0;

	if (!domain || !domain->provider || !domain->provider->registered)
		return ENODEV;
	if (depth >= POWER_DOMAIN_MAX_DEPTH)
		return ELOOP;
	for (i = 0; i < depth; i++)
		if (stack[i] == domain)
			return ELOOP;
	stack[depth] = domain;
	if (!domain->use_count)
		return EALREADY;
	if (--domain->use_count)
		return 0;
	if (domain->flags & POWER_DOMAIN_ALWAYS_ON)
		return 0;
	/* A deferred or failed probe must not cut power the firmware left on. */
	if (domain->boot_hold)
		return 0;
	if (domain->ops && domain->ops->power_off) {
		r = domain->ops->power_off(domain);
		if (r) {
			domain->use_count = 1;
			return r;
		}
	}
	domain->powered = false;
	held = domain->parents_held;
	while (domain->parents_held) {
		i = domain->parents_held - 1U;
		r = domain_off_locked(domain_parent_at(domain, i), stack, depth + 1);
		if (r)
			goto rollback;
		domain->parents_held--;
	}
	return 0;
rollback:
	while (domain->parents_held < held) {
		i = domain->parents_held;
		restore = domain_on_locked(domain_parent_at(domain, i), stack, depth + 1);
		if (restore)
			break;
		domain->parents_held++;
	}
	if (!restore && domain->ops && domain->ops->power_on)
		restore = domain->ops->power_on(domain);
	if (!restore)
		domain->powered = true;
	domain->use_count = 1;
	return restore ? restore : r;
}

static int domain_on_locked(power_domain *domain, power_domain **stack,
			    unsigned int depth)
{
	unsigned int i, held, parents;
	int r, rollback = 0;

	if (!domain || !domain->provider || !domain->provider->registered)
		return ENODEV;
	if (depth >= POWER_DOMAIN_MAX_DEPTH)
		return ELOOP;
	for (i = 0; i < depth; i++)
		if (stack[i] == domain)
			return ELOOP;
	stack[depth] = domain;
	if (domain->use_count) {
		domain->use_count++;
		return 0;
	}
	held = domain->parents_held;
	parents = domain_parent_count(domain);
	while (domain->parents_held < parents) {
		i = domain->parents_held;
		r = domain_on_locked(domain_parent_at(domain, i), stack, depth + 1);
		if (r)
			goto rollback;
		domain->parents_held++;
	}
	r = 0;
	if (domain->powered && domain->ops && domain->ops->adopt)
		r = domain->ops->adopt(domain);
	else if (!domain->powered && domain->ops && domain->ops->power_on)
		r = domain->ops->power_on(domain);
	if (r)
		goto rollback;
	domain->powered = true;
	domain->use_count = 1;
	if (domain->flags & POWER_DOMAIN_ALWAYS_ON)
		domain->parents_pinned = true;
	return 0;
rollback:
	while (domain->parents_held > held) {
		i = domain->parents_held - 1U;
		rollback = domain_off_locked(domain_parent_at(domain, i), stack, depth + 1);
		if (rollback)
			break;
		domain->parents_held--;
	}
	return rollback ? rollback : r;
}

static int domain_release_parents_locked(power_domain *domain)
{
	power_domain *stack[POWER_DOMAIN_MAX_DEPTH] = { domain };
	int r;

	while (domain->parents_held) {
		unsigned int i = domain->parents_held - 1U;

		r = domain_off_locked(domain_parent_at(domain, i), stack, 1);
		if (r)
			return r;
		domain->parents_held--;
	}
	return 0;
}

static int domain_restore_parents_locked(power_domain *domain)
{
	power_domain *stack[POWER_DOMAIN_MAX_DEPTH] = { domain };
	unsigned int parents = domain_parent_count(domain);
	int r;

	while (domain->parents_held < parents) {
		unsigned int i = domain->parents_held;

		r = domain_on_locked(domain_parent_at(domain, i), stack, 1);
		if (r)
			return r;
		domain->parents_held++;
	}
	return 0;
}

int power_domain_power_on(power_domain_handle*handle){
	power_domain*stack[POWER_DOMAIN_MAX_DEPTH]={0};
	int r;
	if(unlikely(!handle||!handle->domain))RET(EINVAL);
	(void)mutex_lock_uninterruptible(&power_domain_lock);
	r=domain_on_locked(handle->domain,stack,0);
	if(!r)handle->enable_count++;
	if(!r&&handle->consumer&&handle->consumer->status==DEVICE_STARTED)
		handle->domain->boot_hold=false;
	mutex_unlock(&power_domain_lock);
	return r;
}

void power_domain_boot_handoff_complete(device *consumer)
{
	power_domain_handle *handle;

	if (!consumer)
		return;
	(void)mutex_lock_uninterruptible(&power_domain_lock);
	for (handle = power_domain_handles; handle; handle = handle->next)
		if (handle->consumer == consumer && handle->domain && handle->enable_count)
			handle->domain->boot_hold = false;
	mutex_unlock(&power_domain_lock);
}

int power_domain_power_off(power_domain_handle*handle){
	power_domain*stack[POWER_DOMAIN_MAX_DEPTH]={0};
	int r;
	if(unlikely(!handle||!handle->domain))RET(EINVAL);
	(void)mutex_lock_uninterruptible(&power_domain_lock);
	if(!handle->enable_count)r=EALREADY;
	else{
		r=domain_off_locked(handle->domain,stack,0);
		if(!r)handle->enable_count--;
	}
	mutex_unlock(&power_domain_lock);
	return r;
}

static bool inherits_performance(power_domain *domain)
{
	return domain->parent && !domain->num_additional_parents &&
		(!domain->ops || !domain->ops->set_performance_state);
}

static uint32_t aggregate_performance(power_domain *domain,
				      power_domain_handle *exclude, uint32_t state)
{
	power_domain_provider *provider;
	power_domain_handle *it;
	unsigned int i;

	for (it = power_domain_handles; it; it = it->next)
		if (it != exclude && it->domain == domain &&
		    it->performance_state > state)
			state = it->performance_state;
	for (provider = power_domain_providers; provider; provider = provider->next)
		for (i = 0; i < provider->num_domains; i++) {
			power_domain *child = provider->domains[i];

			if (child && inherits_performance(child) &&
			    child->parent == domain && child->performance_state > state)
				state = child->performance_state;
		}
	return state;
}

static int validate_performance(power_domain *domain, uint32_t state,
				unsigned int depth)
{
	int r;

	if (depth >= POWER_DOMAIN_MAX_DEPTH)
		return ELOOP;
	if (!domain->provider || !domain->provider->registered)
		return ENODEV;
	if (domain->ops && domain->ops->validate_performance_state) {
		r = domain->ops->validate_performance_state(domain, state);
		if (r)
			return r;
	}
	if (domain->ops && domain->ops->set_performance_state)
		return 0;
	/* No local OPP table: inherit one parent's levels without translation. */
	if (inherits_performance(domain))
		return validate_performance(domain->parent, state, depth + 1);
	/* With no parent to inherit from, genpd keeps the level without acting on it. */
	return domain->parent ? (state ? ENOTSUP : 0) : 0;
}

static int update_performance(power_domain *domain, uint32_t target,
			      unsigned int depth)
{
	uint32_t previous = domain->performance_state;
	int r = 0;

	if (depth >= POWER_DOMAIN_MAX_DEPTH)
		return ELOOP;
	if (inherits_performance(domain)) {
		domain->performance_state = target;
		r = update_performance(domain->parent,
			aggregate_performance(domain->parent, NULL, 0), depth + 1);
		if (r)
			domain->performance_state = previous;
		return r;
	}
	if (domain->ops && domain->ops->set_performance_state)
		r = domain->ops->set_performance_state(domain, target);
	else
		r = domain->parent && target ? ENOTSUP : 0;
	if (!r)
		domain->performance_state = target;
	return r;
}

static int set_performance_state_locked(power_domain_handle *handle,
					uint32_t state)
{
	power_domain *domain = handle->domain;
	int r = validate_performance(domain, state, 0);

	if (!r)
		r = update_performance(domain,
			aggregate_performance(domain, handle, state), 0);
	if (!r)
		handle->performance_state = state;
	return r;
}

int power_domain_set_performance_state(power_domain_handle *handle, uint32_t state)
{
	int r;

	if (!handle || !handle->domain)
		return EINVAL;
	(void)mutex_lock_uninterruptible(&power_domain_lock);
	r = set_performance_state_locked(handle, state);
	mutex_unlock(&power_domain_lock);
	return r;
}

static int power_domain_put_checked(power_domain_handle *handle)
{
	power_domain_handle **at;
	int r = 0;

	if (!handle)
		return 0;
	while (handle->enable_count) {
		r = power_domain_power_off(handle);
		if (r)
			goto busy;
	}
	(void)mutex_lock_uninterruptible(&power_domain_lock);
	if (handle->performance_state)
		r = set_performance_state_locked(handle, 0);
	mutex_unlock(&power_domain_lock);
	if (r)
		goto busy;
	(void)mutex_lock_uninterruptible(&power_domain_lock);
	for (at = &power_domain_handles; *at && *at != handle; at = &(*at)->next)
		;
	if (*at)
		*at = handle->next;
	mutex_unlock(&power_domain_lock);
	free(handle);
	return 0;
busy:
	if (handle->consumer)
		handle->consumer->remove_pending = true;
	return r;
}

void power_domain_put(power_domain_handle *handle)
{
	(void)power_domain_put_checked(handle);
}

static int required_state(device*consumer,unsigned index,uint32_t*state){
	of_phandle_args opp;
	fdt tree=of_node_get_fdt(&consumer->of);
	const fdt32_t*values;
	int length,parent,r;
	*state=0;
	if(!tree)return 0;
	values=fdt_getprop(tree,consumer->of.node,"required-opps",&length);
	if(!values)return length==-FDT_ERR_NOTFOUND?0:EINVAL;
	if(length<0||length%(int)sizeof(*values))return EINVAL;
	if(index>=(unsigned)length/sizeof(*values)||!fdt32_to_cpu(values[index]))return 0;
	if((r=of_parse_phandle_with_fixed_args(&consumer->of,"required-opps",0,(int)index,&opp)))return r;
	parent=fdt_parent_offset(tree,opp.node.node);
	if(parent<0||!fdt_is_enabled(tree,parent)||!of_is_enabled(&opp.node))return ENODEV;
	if(of_count_u32(&opp.node,"opp-level")!=1)return EINVAL;
	return of_read_u32(&opp.node,"opp-level",state);
}

int power_domain_attach_all(device*consumer){
	power_domain_handle*handle;
	uint32_t state;
	int count,i,r;
	if(unlikely(!consumer))return EINVAL;
	(void)mutex_lock_uninterruptible(&power_domain_lock);
	for(handle=power_domain_handles;handle;handle=handle->next)
		if(handle->consumer==consumer&&handle->automatic)break;
	mutex_unlock(&power_domain_lock);
	if(handle)return 0;
	if(of_count_u32(&consumer->of,"power-domains")<0)return 0;
	count=of_count_phandle_with_args(
		&consumer->of,"power-domains","#power-domain-cells"
	);
	if(count<0)return -count;
	for(i=0;i<count;i++){
		handle=get_index_internal(consumer,(unsigned)i,false);
		if(!handle){
			r=errno?:EIO;
			goto fail;
		}
		handle->automatic=true;
		r=required_state(consumer,(unsigned)i,&state);
		if(!r&&state)r=power_domain_set_performance_state(handle,state);
		if(!r&&state)dev_debug(consumer,"required state %u for power domain %s",state,handle->domain->name?:"unnamed");
		if(!r)r=power_domain_power_on(handle);
		if(r){
			power_domain_put(handle);
			goto fail;
		}
	}
	return 0;
fail:
	{
		int cleanup = power_domain_detach_all(consumer);

		return cleanup ? cleanup : r;
	}
}

int power_domain_detach_all(device *consumer)
{
	power_domain_handle *handle;
	int r;

	if (!consumer)
		return 0;
	for (;;) {
		(void)mutex_lock_uninterruptible(&power_domain_lock);
		for (handle = power_domain_handles; handle; handle = handle->next)
			if (handle->consumer == consumer && handle->automatic)
				break;
		mutex_unlock(&power_domain_lock);
		if (!handle)
			return 0;
		r = power_domain_put_checked(handle);
		if (r)
			return r;
	}
}

static bool domain_consumers_bound(power_domain*domain,device_dt_sync*state){
	power_domain_provider*provider=domain->provider;
	fdt tree=provider->of_node_valid?provider->of_fdt:of_node_get_fdt(&provider->dev->of);
	int source=provider->of_node_valid?provider->of_node:provider->dev->of.node;
	int off=-1;
	if(!tree)return false;
	while((off=fdt_next_node(tree,off,NULL))>=0){
		bool enabled=true;
		for(int parent=off;parent>=0;parent=fdt_parent_offset(tree,parent))
			if(!fdt_is_enabled(tree,parent)){enabled=false;break;}
		if(!enabled)continue;
		of_node node={.fdt=&tree,.node=off};
		for(unsigned index=0;;index++){
			of_phandle_args args;
			int r=of_parse_phandle_with_args(&node,"power-domains","#power-domain-cells",index,&args);
			if(r==ENOENT)break;
			if(r)return false;
			if(of_node_get_fdt(&args.node)!=tree||args.node.node!=source)continue;
			power_domain*target=provider->xlate?
				provider->xlate(provider,args.args,args.args_count):
				power_domain_simple_xlate(provider,args.args,args.args_count);
			if(target==domain&&!device_dt_consumers_bound(state,&node))return false;
		}
	}
	return true;
}

void power_domain_sync_state(void){
	(void)mutex_lock_uninterruptible(&power_domain_lock);
	if(!boot_synced)goto out;
	for(power_domain_provider*provider=power_domain_providers;provider;provider=provider->next){
		if(provider->dev->status!=DEVICE_STARTED||provider->dev->probe_running)continue;
		bool pending=false;
		for(unsigned i=0;i<provider->num_domains;i++){
			power_domain*domain=provider->domains[i];
			if(domain&&!domain->state_synced&&domain->ops&&domain->ops->sync_state)pending=true;
		}
		if(!pending)continue;
		fdt tree=provider->of_node_valid?provider->of_fdt:of_node_get_fdt(&provider->dev->of);
		of_node node={.fdt=&tree,.node=provider->of_node_valid?provider->of_node:provider->dev->of.node};
		device_dt_sync*state=device_dt_sync_snapshot(&node);
		if(!state)continue;
		for(unsigned i=0;i<provider->num_domains;i++){
			power_domain*domain=provider->domains[i];
			if(!domain||domain->state_synced||!domain->ops||!domain->ops->sync_state)continue;
			if(!domain_consumers_bound(domain,state))continue;
			int r=domain->ops->sync_state(domain);
			if(!r)domain->state_synced=true;
			else log_warn("%s: power domain sync failed: %s",domain->name,strerror(r));
		}
		device_dt_sync_put(state);
	}
out:
	mutex_unlock(&power_domain_lock);
}

static void power_domain_boot_sync(void){
	(void)mutex_lock_uninterruptible(&power_domain_lock);
	boot_synced=true;
	mutex_unlock(&power_domain_lock);
	power_domain_sync_state();
}
REGISTER_PROBE_INIT(power_domain_boot_sync);

void power_domain_test_boot_sync(bool synced){
	(void)mutex_lock_uninterruptible(&power_domain_lock);
	boot_synced=synced;
	mutex_unlock(&power_domain_lock);
}
