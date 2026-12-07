/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel clock framework
 *
 */

#define TAG "clock"
#include"clock-core.h"
#include<kernel/task/sync.h>

spinlock clock_lock=spinlock_initiator;
static mutex clock_registration_lock=mutex_initiator("clock-registration");
static clk_provider*providers;
static clk_hw*clocks;
static clk*handles;
static struct clk_firmware_binding*firmware_bindings;

int clk_firmware_binding_register(struct clk_firmware_binding*binding){
	struct clk_firmware_binding*at;
	if(!binding||!binding->count||!binding->resolve)return EINVAL;
	spinlock_lock(&clock_lock);
	for(at=firmware_bindings;at&&at!=binding;at=at->next);
	if(!at){
		binding->next=firmware_bindings;
		firmware_bindings=binding;
	}
	spinlock_unlock(&clock_lock);
	return at?EEXIST:0;
}

static int firmware_binding(of_node*node,struct clk_firmware_binding**out){
	struct clk_firmware_binding*at,*found=NULL;
	int count=0;
	for(at=firmware_bindings;at;at=at->next){
		int r=at->count(node);
		if(r==-ENOENT)continue;
		if(r<0)return r;
		if(found)return -EEXIST;
		found=at;
		count=r;
	}
	*out=found;
	return found?count:0;
}

int clk_get_count(device*consumer){
	struct clk_firmware_binding*binding;
	of_node*node=consumer?&consumer->of:NULL;
	fdt tree=node?of_node_get_fdt(node):NULL;
	if(!tree)return -ENODEV;
	if(fdt_getprop(tree,node->node,"clocks",NULL))
		return of_count_phandle_with_args(node,"clocks","#clock-cells");
	return firmware_binding(node,&binding);
}

bool clk_consumer_owns_hw(device *consumer, clk_hw *hw)
{
	clk *handle;
	bool owned = false;

	spinlock_lock(&clock_lock);
	for (handle = handles; handle; handle = handle->next)
		if (handle->consumer == consumer && handle->hw == hw &&
		    handle->prepare_count && handle->enable_count) {
			owned = true;
			break;
		}
	spinlock_unlock(&clock_lock);
	return owned;
}

clk_hw*hw_parent(clk_hw*hw){
	unsigned id=0;
	if(!hw||!hw->num_parents||!hw->parents)return NULL;
	if(hw->ops&&hw->ops->get_parent)id=hw->ops->get_parent(hw);
	return id<hw->num_parents?hw->parents[id]:NULL;
}

int clk_hw_register(clk_hw*hw){
	clk_hw*it;
	if(unlikely(!hw||!hw->name||!hw->ops))RET(EINVAL);
	(void)mutex_lock_uninterruptible(&clock_registration_lock);
	spinlock_lock(&clock_lock);
	for(it=clocks;it;it=it->next)if(it==hw||strcmp(it->name,hw->name)==0)break;
	if(it){
		spinlock_unlock(&clock_lock);
		mutex_unlock(&clock_registration_lock);
		RET(EEXIST);
	}
	hw->transition_pending=false;
	hw->transition_enable=false;
	hw->transition_disable_pending=false;
	hw->transition_unprepare_pending=false;
	hw->transition_disable_warned=false;
	hw->transition_unprepare_warned=false;
	hw->transition_owner=NULL;
	hw->state_generation=0;
	hw->next=clocks;
	clocks=hw;
	spinlock_unlock(&clock_lock);
	mutex_unlock(&clock_registration_lock);
	return 0;
}

static bool clk_hw_in_set(clk_hw*hw,clk_hw*const*hws,size_t count){
	for(size_t i=0;i<count;i++)if(hws[i]==hw)return true;
	return false;
}

int clk_hw_bulk_unregister(clk_hw*const*hws,size_t count){
	clk_hw**at,*child,*hw;
	clk*handle;
	size_t i,j;
	unsigned parent;
	int r=0;
	if(unlikely(count&&!hws))RET(EINVAL);
	(void)mutex_lock_uninterruptible(&clock_registration_lock);
	spinlock_lock(&clock_lock);
	for(i=0;i<count&&!r;i++){
		if(!(hw=hws[i]))continue;
		for(j=0;j<i;j++)if(hws[j]==hw)break;
		if(j<i){
			r=EINVAL;
			break;
		}
		if(hw->provider&&hw->provider->registered){
			r=EBUSY;
			break;
		}
		for(at=&clocks;*at&&*at!=hw;at=&(*at)->next);
		if(!*at){
			r=ENOENT;
			break;
		}
		for(handle=handles;handle;handle=handle->next)
			if(handle->hw==hw)break;
		if (handle || hw->prepare_count || hw->enable_count || hw->transition_pending ||
		    clk_hw_boot_protected(hw)) {
			r=EBUSY;
			break;
		}
	}
	for(child=clocks;child&&!r;child=child->next){
		if(clk_hw_in_set(child,hws,count)||!child->parents)continue;
		for(parent=0;parent<child->num_parents;parent++)
			if(clk_hw_in_set(child->parents[parent],hws,count))break;
		if(parent<child->num_parents)r=EBUSY;
	}
	if(!r)for(i=0;i<count;i++)if((hw=hws[i])){
		for(at=&clocks;*at&&*at!=hw;at=&(*at)->next);
		*at=hw->next;
		hw->next=NULL;
	}
	spinlock_unlock(&clock_lock);
	for(i=0;i<count&&!r;i++)if(hws[i])clk_bus_remove(hws[i]);
	for(i=0;i<count&&!r;i++)if(hws[i])hws[i]->provider=NULL;
	mutex_unlock(&clock_registration_lock);
	return r;
}

int clk_hw_unregister(clk_hw*hw){
	if(unlikely(!hw))RET(EINVAL);
	return clk_hw_bulk_unregister(&hw,1);
}

clk_hw*clk_hw_get_by_name(const char*name){
	clk_hw*hw;
	if(unlikely(!name||!*name)){
		SETERR(EINVAL);
		return NULL;
	}
	spinlock_lock(&clock_lock);
	for(hw=clocks;hw&&strcmp(hw->name,name)!=0;hw=hw->next);
	spinlock_unlock(&clock_lock);
	if(!hw)SETERR(ENOENT);
	return hw;
}

clk_hw*clk_provider_simple_xlate(clk_provider*provider,const uint32_t*args,unsigned count){
	unsigned id=0;
	if(!provider||count!=provider->clock_cells)return NULL;
	if(count)id=args[0];
	return id<provider->num_clocks?provider->clocks[id]:NULL;
}

static unsigned provider_generation;

unsigned clk_provider_generation(void){
	return __atomic_load_n(&provider_generation,__ATOMIC_ACQUIRE);
}

int clk_provider_register(clk_provider*provider){
	clk_provider*it;
	clk_provider**at;
	clk_hw*hw,*registered;
	of_node provider_node;
	fdt provider_tree;
	unsigned i;
	int r;
	if(unlikely(!provider||!provider->dev||!provider->clocks||!provider->num_clocks))RET(EINVAL);
	if(unlikely(provider->clock_cells>OF_MAX_PHANDLE_ARGS))RET(E2BIG);
	if(unlikely(provider->of_node_valid&&(!provider->of_fdt||provider->of_node<0||!fdt_get_name((fdt)provider->of_fdt,provider->of_node,NULL))))
		RET(EINVAL);
	spinlock_lock(&clock_lock);
	for(it=providers;it;it=it->next){
		if(it==provider)break;
		if(provider->of_node_valid||it->of_node_valid){
			if(provider->of_node_valid&&it->of_node_valid&&provider->of_fdt==it->of_fdt&&provider->of_node==it->of_node)break;
		}else if(it->dev==provider->dev)break;
	}
	if(it){
		spinlock_unlock(&clock_lock);
		RET(EEXIST);
	}
	for(i=0;i<provider->num_clocks;i++)if((hw=provider->clocks[i])){
		for(registered=clocks;registered&&registered!=hw;registered=registered->next);
		if(!registered){
			spinlock_unlock(&clock_lock);
			RET(ENOENT);
		}
		if(hw->provider&&hw->provider!=provider){
			spinlock_unlock(&clock_lock);
			RET(EBUSY);
		}
	}
	for(i=0;i<provider->num_clocks;i++)
		if(provider->clocks[i])provider->clocks[i]->provider=provider;
	provider->next=providers;
	providers=provider;
	provider->registered=false;
	provider->configuring=true;
	spinlock_unlock(&clock_lock);
	r = clk_provider_boot_handoff(provider);
	if (!r && provider->of_node_valid) {
		provider_tree=(fdt)provider->of_fdt;
		provider_node=(of_node){.fdt=&provider_tree,.node=provider->of_node};
		r=clk_set_defaults_node(provider->dev,&provider_node,true);
	} else if (!r) {
		r = clk_set_defaults(provider->dev, true);
	}
	spinlock_lock(&clock_lock);
	if(unlikely(r!=0))goto fail;
	provider->configuring=false;
	spinlock_unlock(&clock_lock);
	for(i=0;i<provider->num_clocks;i++)if(provider->clocks[i]&&
	   (r=clk_bus_add(provider->clocks[i],true)))break;
	if(unlikely(r!=0)){
		for(i=0;i<provider->num_clocks;i++)
			if(provider->clocks[i])clk_bus_remove(provider->clocks[i]);
		spinlock_lock(&clock_lock);
		goto fail;
	}
	spinlock_lock(&clock_lock);
	provider->registered=true;
	__atomic_add_fetch(&provider_generation,1,__ATOMIC_RELEASE);
	spinlock_unlock(&clock_lock);
	return 0;
fail:
	for(at=&providers;*at&&*at!=provider;at=&(*at)->next);
	if(*at){
		*at=provider->next;
		for(i=0;i<provider->num_clocks;i++)
			if(provider->clocks[i]&&provider->clocks[i]->provider==provider)
				provider->clocks[i]->provider=NULL;
		provider->next=NULL;
		provider->registered=false;
		provider->configuring=false;
	}
	spinlock_unlock(&clock_lock);
	clk_provider_boot_handoff_abort(provider);
	return SETERR(r);
}

int clk_provider_unregister(clk_provider*provider){
	clk_provider**it;
	clk_hw*child,*hw;
	clk*handle;
	unsigned i,j;
	if(unlikely(!provider))RET(EINVAL);
	spinlock_lock(&clock_lock);
	if(provider->configuring){
		spinlock_unlock(&clock_lock);
		RET(EBUSY);
	}
	for(handle=handles;handle;handle=handle->next)
		if(handle->hw&&handle->hw->provider==provider)break;
	if(handle){
		spinlock_unlock(&clock_lock);
		RET(EBUSY);
	}
	/* Preflight every published clock before unpublishing the provider. */
	/* This keeps a failed remove retryable instead of leaving half a provider. */
	for(i=0;i<provider->num_clocks;i++)if((hw=provider->clocks[i])){
		if(hw->prepare_count||hw->enable_count){
			spinlock_unlock(&clock_lock);
			RET(EBUSY);
		}
		for(child=clocks;child;child=child->next){
			if(child->provider==provider||!child->parents)continue;
			for(j=0;j<child->num_parents;j++)if(child->parents[j]==hw)break;
			if(j<child->num_parents){
				spinlock_unlock(&clock_lock);
				RET(EBUSY);
			}
		}
	}
	for(it=&providers;*it&&*it!=provider;it=&(*it)->next);
	if(!*it){
		spinlock_unlock(&clock_lock);
		RET(ENOENT);
	}
	*it=provider->next;
	provider->next=NULL;
	provider->registered=false;
	provider->configuring=false;
	spinlock_unlock(&clock_lock);
	for(i=0;i<provider->num_clocks;i++)
		if(provider->clocks[i])clk_bus_remove(provider->clocks[i]);
	clk_provider_boot_handoff_abort(provider);
	return 0;
}

static int provider_lookup_locked(device*dev,fdt tree,int node,const uint32_t*args,unsigned count,device*consumer,bool allow_probing,clk_hw**out){
	clk_provider*provider;
	clk_provider_xlate xlate;
	bool match;
	if(out)*out=NULL;
	for(provider=providers;provider;provider=provider->next){
		if(!provider->registered&&!(provider->configuring&&allow_probing&&provider->dev==consumer))
			continue;
		if(provider->of_node_valid)
			match=provider->of_fdt==tree&&provider->of_node==node;
		else match=provider->dev==dev;
		if(!match)continue;
		if (provider->dev->remove_pending)
			return EPROBE_DEFER;
		if(provider->dev->status!=DEVICE_STARTED&&!(allow_probing&&provider->dev==consumer&&provider->dev->status==DEVICE_PROBING))
			return EPROBE_DEFER;
		xlate=provider->xlate;
		if(!xlate)xlate=clk_provider_simple_xlate;
		if(!xlate)return EINVAL;
		if(out)*out=xlate(provider,args,count);
		return out&&*out?0:EINVAL;
	}
	return EPROBE_DEFER;
}

static int clk_get_from_args(device*consumer,const of_phandle_args*args,bool allow_probing,clk**out){
	clk*clock;
	clk_hw*hw;
	device*provider_dev;
	fdt tree;
	int r;
	if(out)*out=NULL;
	if(unlikely(!consumer||!args||!out))return EINVAL;
	tree=of_node_get_fdt((of_node*)&args->node);
	if(unlikely(!tree))return ENODEV;
	provider_dev=device_find_by_node(tree,args->node.node);
	if(unlikely(!(clock=zalloc(sizeof(*clock)))))return ENOMEM;
	spinlock_lock(&clock_lock);
	r=provider_lookup_locked(
		provider_dev,
		tree,
		args->node.node,
		args->args,
		(unsigned)args->args_count,
		consumer,
		allow_probing,
		&hw
	);
	if(r){
		spinlock_unlock(&clock_lock);
		if(r==EPROBE_DEFER)device_defer_supplier(consumer,&args->node,"clocks");
		free(clock);
		return r;
	}
	clock->hw=hw;
	clock->consumer=consumer;
	clock->next=handles;
	handles=clock;
	spinlock_unlock(&clock_lock);
	*out=clock;
	return 0;
}

int clk_get_args(of_node*node,const char*id,unsigned index,of_phandle_args*args){
	int r;
	fdt tree;
	if(!node||!args)
		return EINVAL;
	tree=of_node_get_fdt(node);
	if(id)
		r=of_parse_phandle_with_args_by_name(node,"clocks","#clock-cells","clock-names",id,args);
	else
		r=of_parse_phandle_with_args(node,"clocks","#clock-cells",(int)index,args);
	if(tree&&!fdt_getprop(tree,node->node,"clocks",NULL)){
		struct clk_firmware_binding*binding=NULL;
		int count=firmware_binding(node,&binding);
		if(count<0)r=-count;
		else if(binding)
			r=binding->resolve(node,id,index,args);
	}
	return r;
}

static clk*clk_get_internal(device*consumer,of_node*node,const char*id,unsigned index,bool optional){
	clk*clock=NULL;
	of_phandle_args args;
	int r;
	if(unlikely(!consumer||!node))
		EPRET(EINVAL);
	r=clk_get_args(node,id,index,&args);
	if(r){
		if(optional&&(r==ENOENT||r==ENODEV)){
			errno=0;
			return NULL;
		}
		EPRET(r);
	}
	if((r=clk_get_from_args(consumer,&args,false,&clock))!=0)EPRET(r);
	return clock;
}

clk*clk_get(device*consumer,const char*id){
	return clk_get_internal(consumer,consumer?&consumer->of:NULL,id,0,false);
}
clk*clk_get_by_name(device*consumer,const char*name){
	clk*clock;
	clk_hw*hw;
	int r=0;
	if(unlikely(!consumer||!name||!*name))EPRET(EINVAL);
	if(unlikely(!(clock=zalloc(sizeof(*clock)))))EPRET(ENOMEM);
	spinlock_lock(&clock_lock);
	for(hw=clocks;hw&&strcmp(hw->name,name)!=0;hw=hw->next);
	if(!hw)r=ENOENT;
	else if(
		hw->provider&&
		(!hw->provider->registered || !hw->provider->dev ||
		 hw->provider->dev->remove_pending ||
		 hw->provider->dev->status != DEVICE_STARTED)
	)r=EPROBE_DEFER;
	if(r){
		spinlock_unlock(&clock_lock);
		free(clock);
		EPRET(r);
	}
	clock->hw=hw;
	clock->consumer=consumer;
	clock->next=handles;
	handles=clock;
	spinlock_unlock(&clock_lock);
	return clock;
}
clk*clk_get_index(device*consumer,unsigned index){
	if(unlikely(index>INT_MAX))EPRET(EOVERFLOW);
	return clk_get_internal(consumer,consumer?&consumer->of:NULL,NULL,index,false);
}
clk*clk_get_optional(device*consumer,const char*id){
	return clk_get_internal(consumer,consumer?&consumer->of:NULL,id,0,true);
}
clk*clk_get_from_node(device*consumer,of_node*node,const char*id){
	return clk_get_internal(consumer,node,id,0,false);
}
clk*clk_get_index_from_node(device*consumer,of_node*node,unsigned index){
	if(unlikely(index>INT_MAX))EPRET(EOVERFLOW);
	return clk_get_internal(consumer,node,NULL,index,false);
}
clk*clk_get_optional_from_node(device*consumer,of_node*node,const char*id){
	return clk_get_internal(consumer,node,id,0,true);
}

void clk_put(clk*clock){
	clk**it;
	if(!clock)return;
	spinlock_lock(&clock_lock);
	for(it=&handles;*it&&*it!=clock;it=&(*it)->next);
	if(*it)*it=clock->next;
	spinlock_unlock(&clock_lock);
	free(clock);
}

static bool clk_assignment_is_self(of_node*node,const of_phandle_args*args){
	return node&&args&&node->node==args->node.node&&
		of_node_get_fdt(node)==of_node_get_fdt((of_node*)&args->node);
}

void clk_release_parent_assignments(clk_parent_assignment*assignments,size_t count){
	for(size_t i=0;i<count;i++){
		clk_put(assignments[i].clock);
		clk_put(assignments[i].parent);
	}
	free(assignments);
}

void clk_release_rate_assignments(clk_rate_assignment*assignments,size_t count){
	for(size_t i=0;i<count;i++)clk_put(assignments[i].clock);
	free(assignments);
}

int clk_collect_parent_assignments(device*dev,of_node*node,bool clk_supplier,clk_parent_assignment**out,size_t*out_count,bool*skip){
	clk_parent_assignment*assignments;
	of_phandle_args args;
	clk*clock,*parent;
	size_t used=0;
	int count,r;
	bool self;
	*out=NULL;
	*out_count=0;
	count=of_count_phandle_with_args(node,"assigned-clock-parents","#clock-cells");
	if(count<=0){
		if(count==-EINVAL)
			dev_warn(dev,"invalid assigned-clock-parents property");
		return 0;
	}
	if((size_t)count>SIZE_MAX/sizeof(*assignments))return EOVERFLOW;
	if(!(assignments=zalloc((size_t)count*sizeof(*assignments))))return ENOMEM;
	for(int index=0;index<count;index++){
		r=of_parse_phandle_with_args(node,"assigned-clock-parents","#clock-cells",index,&args);
		if(r==ENOENT)continue;
		if(r)goto fail;
		self=clk_assignment_is_self(node,&args);
		if(self&&!clk_supplier){
			*skip=true;
			goto done;
		}
		if((r=clk_get_from_args(dev,&args,self&&clk_supplier,&parent))!=0)
			goto fail;
		r=of_parse_phandle_with_args(node,"assigned-clocks","#clock-cells",index,&args);
		if(r){
			clk_put(parent);
			goto fail;
		}
		self=clk_assignment_is_self(node,&args);
		if(self&&!clk_supplier){
			clk_put(parent);
			*skip=true;
			goto done;
		}
		if((r=clk_get_from_args(dev,&args,self&&clk_supplier,&clock))!=0){
			clk_put(parent);
			goto fail;
		}
		assignments[used++]=(clk_parent_assignment){
			.clock=clock,
			.parent=parent,
			.index=(unsigned)index,
		};
	}
	*out=assignments;
	*out_count=used;
	return 0;
done:
	clk_release_parent_assignments(assignments,used);
	return 0;
fail:
	clk_release_parent_assignments(assignments,used);
	return r;
}

int clk_collect_rate_assignments(device*dev,of_node*node,bool clk_supplier,clk_rate_assignment**out,size_t*out_count,bool*skip){
	clk_rate_assignment*assignments;
	of_phandle_args args;
	uint64_t rate;
	clk*clock;
	size_t used=0;
	int count,count64,r;
	bool self,use64;
	*out=NULL;
	*out_count=0;
	count=of_count_u32(node,"assigned-clock-rates");
	count64=of_count_u64(node,"assigned-clock-rates-u64");
	if(count64>0){
		count=count64;
		use64=true;
	}
	else if(count>0)use64=false;
	else return 0;
	if((size_t)count>SIZE_MAX/sizeof(*assignments))return EOVERFLOW;
	if(!(assignments=zalloc((size_t)count*sizeof(*assignments))))return ENOMEM;
	for(int index=0;index<count;index++){
		if(use64){
			r=of_read_u64_index(node,"assigned-clock-rates-u64",index,&rate);
			if(r<0){
				r=EINVAL;
				goto fail;
			}
		}else{
			uint32_t rate32=0;
			r=of_read_u32_index(node,"assigned-clock-rates",index,&rate32);
			if(r<0){
				r=EINVAL;
				goto fail;
			}
			rate=rate32;
		}
		if(!rate)continue;
		r=of_parse_phandle_with_args(node,"assigned-clocks","#clock-cells",index,&args);
		if(r==ENOENT)continue;
		if(r)goto fail;
		self=clk_assignment_is_self(node,&args);
		if(self&&!clk_supplier){
			*skip=true;
			goto done;
		}
		if((r=clk_get_from_args(dev,&args,self&&clk_supplier,&clock))!=0)
			goto fail;
		assignments[used++]=(clk_rate_assignment){
			.clock=clock,
			.rate=rate,
			.index=(unsigned)index,
		};
	}
	*out=assignments;
	*out_count=used;
	return 0;
done:
	clk_release_rate_assignments(assignments,used);
	return 0;
fail:
	clk_release_rate_assignments(assignments,used);
	return r;
}
