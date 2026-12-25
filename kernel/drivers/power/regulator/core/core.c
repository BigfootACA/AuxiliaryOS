/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Regulator framework
 */

#include "regulator-private.h"
#include<kernel/firmware/machine-description.h>

static list_ext*regulators;
static spinlock regulator_lock=spinlock_initiator;

static bool has_of_node(const of_node*node){
	return node&&of_node_get_fdt((of_node*)node)!=NULL;
}

static bool same_node(const of_node*a,const of_node*b){
	/*
	 * A provider registered without a device-tree node has a zeroed of_node.
	 * Two of those must not compare equal, or the second non-firmware rail
	 * would collide with the first and be rejected as a duplicate.
	 */
	if(!has_of_node(a)||!has_of_node(b))return false;
	return a->node==b->node&&of_node_get_fdt((of_node*)a)==
		of_node_get_fdt((of_node*)b);
}

static regulator_dev*find_rdev_by_node_locked(const of_node*node){
	list_ext*l;
	if((l=list_first_ext(regulators)))do{
		LIST_DATA_DECLARE(rdev,l,regulator_dev*);
		if(rdev&&rdev->registered&&same_node(&rdev->of_node,node))return rdev;
	}while((l=list_next_ext(l)));
	return NULL;
}

static regulator_dev*find_rdev_by_name_locked(const char*name){
	list_ext*l;
	if((l=list_first_ext(regulators)))do{
		LIST_DATA_DECLARE(rdev,l,regulator_dev*);
		if(!rdev||!rdev->registered||!rdev->name)continue;
		if(strcmp(rdev->name,name)==0)return rdev;
	}while((l=list_next_ext(l)));
	return NULL;
}

static bool rdev_in_set(regulator_dev*rdev,regulator_dev*const*rdevs,size_t count){
	for(size_t i=0;i<count;i++)if(rdevs[i]==rdev)return true;
	return false;
}

/*
 * The provider of "<id>-supply": the live DT's phandle, or, when the live node
 * states none, the supply a machine description names for it
 * (docs/design/described-supplies.md 3.3); *described says which.
 */
static int lookup_supply_node(const of_node*consumer,const char*id,of_node*provider,bool*described){
	char prop[128];
	of_phandle_args args;
	int r;
	if(described)*described=false;
	if(unlikely(!consumer||!of_node_get_fdt((of_node*)consumer)||!id||!*id||!provider))return EINVAL;
	if(snprintf(prop,sizeof(prop),"%s-supply",id)>=(int)sizeof(prop))return ENAMETOOLONG;
	r=of_parse_phandle_with_fixed_args((of_node*)consumer,prop,0,0,&args);
	if(r==ENOENT&&of_count_u8((of_node*)consumer,prop)>=0)return EPROBE_DEFER;
	if(r==ENOENT&&described&&!machine_description_supply(consumer,id,provider)){
		*described=true;
		return 0;
	}
	if(r)return r;
	*provider=args.node;
	return 0;
}

static int resolve_parent(regulator_dev*rdev){
	of_node provider;
	regulator_dev*supply;
	int r;
	if(!rdev->desc->supply_name||!*rdev->desc->supply_name)return 0;
	if(rdev->supply)return 0;
	/* Without a device-tree node there is no phandle to follow. */
	if(!has_of_node(&rdev->supply_of_node))return 0;
	r=lookup_supply_node(&rdev->supply_of_node,rdev->desc->supply_name,&provider,NULL);
	if(r)return r==ENOENT?0:r;
	spinlock_lock(&regulator_lock);
	supply=find_rdev_by_node_locked(&provider);
	if(!supply)r=EPROBE_DEFER;
	else if(supply==rdev)r=ELOOP;
	else rdev->supply=supply,r=0;
	spinlock_unlock(&regulator_lock);
	if(r)return r;
	return 0;
}

int regulator_voltage_at(regulator_dev*rdev,unsigned selector){
	uint64_t uv;
	if(unlikely(selector>=rdev->desc->n_voltages))return -EINVAL;
	if(rdev->desc->ops&&rdev->desc->ops->list_voltage)
		return rdev->desc->ops->list_voltage(rdev,selector);
	if(rdev->desc->fixed_uV)return selector==0?(int)rdev->desc->fixed_uV:-EINVAL;
	if(!rdev->desc->uV_step&&rdev->desc->n_voltages>1)return -ENOTSUP;
	uv=(uint64_t)rdev->desc->min_uV+(uint64_t)selector*rdev->desc->uV_step;
	if(uv>INT_MAX)return -ERANGE;
	return (int)uv;
}

bool regulator_voltage_allowed(regulator_dev*rdev,int uv){
	if(uv<0)return false;
	if(rdev->constraints.min_uV&&(uint32_t)uv<rdev->constraints.min_uV)return false;
	if(rdev->constraints.max_uV&&(uint32_t)uv>rdev->constraints.max_uV)return false;
	return true;
}

int regulator_rdev_voltage(regulator_dev*rdev){
	const regulator_ops*ops;
	regulator_dev*supply=NULL;
	int selector,r;
	if(unlikely(!rdev))return -EINVAL;
	mutex_lock_uninterruptible(&rdev->lock);
	ops=rdev->desc->ops;
	if(ops&&ops->get_bypass){
		bool bypass=false;
		r=ops->get_bypass(rdev,&bypass);
		if(r){
			r=r<0?r:-r;
			goto out;
		}
		if(bypass){
			supply=rdev->supply;
			if(!supply){
				r=-EPROBE_DEFER;
				goto out;
			}
			mutex_unlock(&rdev->lock);
			return regulator_rdev_voltage(supply);
		}
	}
	if(ops&&ops->get_voltage_sel){
		selector=ops->get_voltage_sel(rdev);
		r=selector<0?selector:regulator_voltage_at(rdev,(unsigned)selector);
	}else if(ops&&ops->list_voltage&&rdev->desc->n_voltages)
		r=ops->list_voltage(rdev,0);
	else if(rdev->desc->n_voltages==1)
		r=regulator_voltage_at(rdev,0);
	else r=-ENOTSUP;
	out:
	mutex_unlock(&rdev->lock);
	return r;
}

int regulator_rdev_enabled(regulator_dev*rdev){
	const regulator_ops*ops;
	int r;
	if(unlikely(!rdev))return -EINVAL;
	mutex_lock_uninterruptible(&rdev->lock);
	ops=rdev->desc->ops;
	if(ops&&ops->is_enabled)r=ops->is_enabled(rdev);
	else r=rdev->use_count?1:0;
	mutex_unlock(&rdev->lock);
	return r;
}

int regulator_rdev_mode(regulator_dev*rdev){
	const regulator_ops*ops;
	unsigned mode;
	if(unlikely(!rdev))return -EINVAL;
	mutex_lock_uninterruptible(&rdev->lock);
	ops=rdev->desc->ops;
	mode=ops&&ops->get_mode?ops->get_mode(rdev):REGULATOR_MODE_INVALID;
	mutex_unlock(&rdev->lock);
	if(mode>INT_MAX)return -ERANGE;
	return (int)mode;
}

static int regulator_disable_rdev_internal(regulator_dev*rdev,regulator_dev**stack,
	unsigned depth,regulator*owner){
	const regulator_ops*ops;
	unsigned i;
	int r=0;
	if(unlikely(!rdev||depth>=REGULATOR_MAX_DEPTH))return ELOOP;
	for(i=0;i<depth;i++)if(stack[i]==rdev)return ELOOP;
	stack[depth]=rdev;
	mutex_lock_uninterruptible(&rdev->lock);
	if(owner&&!owner->enable_count){
		int error=rdev->constraints.always_on?EPERM:EINVAL;
		mutex_unlock(&rdev->lock);
		return error;
	}
	if(owner&&owner->enable_count>1){
		owner->enable_count--;
		mutex_unlock(&rdev->lock);
		return 0;
	}
	if(!rdev->use_count){
		mutex_unlock(&rdev->lock);
		return EALREADY;
	}
	if(rdev->use_count>1){
		rdev->use_count--;
		if(owner)owner->enable_count--;
		mutex_unlock(&rdev->lock);
		return 0;
	}
	if(rdev->constraints.always_on){
		mutex_unlock(&rdev->lock);
		return EPERM;
	}
	ops=rdev->desc->ops;
	if(ops&&ops->disable)r=ops->disable(rdev);
	if(!r){
		rdev->use_count=0;
		if(owner)owner->enable_count--;
	}
	mutex_unlock(&rdev->lock);
	if(!r&&rdev->supply){
		int pr=regulator_disable_rdev_internal(rdev->supply,stack,depth+1,NULL);
		if(pr&&pr!=EPERM&&pr!=EALREADY)r=pr;
	}
	return r;
}

static int enable_rdev(regulator_dev*rdev,regulator_dev**stack,unsigned depth);

/* Send the enable a rail published while its supply was missing still owes (see enable_deferred). */
static int finish_deferred_enable(regulator_dev*rdev,regulator_dev**stack,unsigned depth){
	const regulator_ops*ops=rdev->desc->ops;
	int r;
	if(!__atomic_load_n(&rdev->enable_deferred,__ATOMIC_ACQUIRE))return 0;
	if((r=resolve_parent(rdev)))return r;
	/* The reference the published enable holds on its supply. */
	if(rdev->supply&&(r=enable_rdev(rdev->supply,stack,depth+1)))return r;
	mutex_lock_uninterruptible(&rdev->lock);
	if(rdev->enable_deferred){
		r=ops&&ops->enable?ops->enable(rdev):0;
		if(!r)rdev->enable_deferred=false;
	}else r=EALREADY;
	mutex_unlock(&rdev->lock);
	if(r&&rdev->supply)regulator_disable_rdev_internal(rdev->supply,stack,depth+1,NULL);
	return r==EALREADY?0:r;
}

static int enable_rdev(regulator_dev*rdev,regulator_dev**stack,unsigned depth){
	const regulator_ops*ops;
	unsigned i;
	int r;
	if(unlikely(!rdev||depth>=REGULATOR_MAX_DEPTH))return ELOOP;
	for(i=0;i<depth;i++)if(stack[i]==rdev)return ELOOP;
	stack[depth]=rdev;
	if((r=resolve_parent(rdev)))return r;
	if((r=finish_deferred_enable(rdev,stack,depth))!=0)return r;
	mutex_lock_uninterruptible(&rdev->lock);
	if(rdev->use_count){
		rdev->use_count++;
		mutex_unlock(&rdev->lock);
		return 0;
	}
	mutex_unlock(&rdev->lock);
	if(rdev->supply&&(r=enable_rdev(rdev->supply,stack,depth+1)))return r;
	mutex_lock_uninterruptible(&rdev->lock);
	if(rdev->use_count){
		rdev->use_count++;
		mutex_unlock(&rdev->lock);
		if(rdev->supply)
			regulator_disable_rdev_internal(rdev->supply,stack,depth+1,NULL);
		return 0;
	}
	ops=rdev->desc->ops;
	if(ops&&ops->enable)r=ops->enable(rdev);
	else r=0;
	if(!r)rdev->use_count=1;
	mutex_unlock(&rdev->lock);
	if(r&&rdev->supply)
		regulator_disable_rdev_internal(rdev->supply,stack,depth+1,NULL);
	return r;
}

static void read_constraints(regulator_dev*rdev,const regulator_config*config){
	uint32_t val;
	rdev->constraints=config->constraints;
	if(!of_read_u32(&rdev->of_node,"regulator-min-microvolt",&val))
		rdev->constraints.min_uV=val;
	if(!of_read_u32(&rdev->of_node,"regulator-max-microvolt",&val))
		rdev->constraints.max_uV=val;
	if(!of_read_u32(&rdev->of_node,"regulator-min-microamp",&val))
		rdev->constraints.min_uA=val;
	if(!of_read_u32(&rdev->of_node,"regulator-max-microamp",&val))
		rdev->constraints.max_uA=val;
	if(of_count_u8(&rdev->of_node,"regulator-always-on")>=0)
		rdev->constraints.always_on=true;
	if(of_count_u8(&rdev->of_node,"regulator-boot-on")>=0)
		rdev->constraints.boot_on=true;
}

/*
 * As Linux machine_constraints_voltage(): a rail whose device tree pins min
 * and max to one voltage gets it at registration (apply_uV), and a rail
 * whose voltage cannot be read back or lies outside its range is brought to
 * the lowest voltage inside it. Without this a voter such as an RPMh LDO or
 * BOB is enabled by its consumer with no voltage request from this processor.
 */
static int apply_voltage_constraints(regulator_dev*rdev){
	const regulator_ops*ops=rdev->desc->ops;
	const uint32_t min_uV=rdev->constraints.min_uV,max_uV=rdev->constraints.max_uV;
	int selector=-1,best_uV=-1,current_selector,current_uV,r;
	if(!min_uV||!max_uV||!ops||!ops->set_voltage_sel)return 0;
	for(unsigned i=0;i<rdev->desc->n_voltages;i++){
		int uV=regulator_voltage_at(rdev,i);
		if(uV<(int)min_uV||uV>(int)max_uV)continue;
		if(best_uV<0||uV<best_uV)best_uV=uV,selector=(int)i;
	}
	if(selector<0)return EINVAL;
	mutex_lock_uninterruptible(&rdev->lock);
	current_selector=ops->get_voltage_sel?ops->get_voltage_sel(rdev):-1;
	current_uV=current_selector>=0?regulator_voltage_at(rdev,(unsigned)current_selector):-1;
	if(current_selector==selector||(min_uV!=max_uV&&current_uV>=(int)min_uV&&current_uV<=(int)max_uV))r=0;
	else r=ops->set_voltage_sel(rdev,(unsigned)selector);
	mutex_unlock(&rdev->lock);
	return r;
}

/* A newly registered rail may be the supply a published rail was waiting for. */
static void retry_deferred_enables(void){
	regulator_dev*pending[64];
	size_t count=0;
	list_ext*l;
	spinlock_lock(&regulator_lock);
	if((l=list_first_ext(regulators)))do{
		LIST_DATA_DECLARE(rdev,l,regulator_dev*);
		if(rdev&&rdev->registered&&__atomic_load_n(&rdev->enable_deferred,__ATOMIC_ACQUIRE)&&count<ARRAY_SIZE(pending))
			pending[count++]=rdev;
	}while((l=list_next_ext(l)));
	spinlock_unlock(&regulator_lock);
	for(size_t i=0;i<count;i++){
		regulator_dev*stack[REGULATOR_MAX_DEPTH];
		int r;
		memzero(stack,sizeof(stack));
		stack[0]=pending[i];
		if((r=finish_deferred_enable(pending[i],stack,0))!=0&&r!=EPROBE_DEFER)
			dev_warn(pending[i]->dev,"%s: deferred enable failed: %s",pending[i]->name,strerror(r));
	}
}

regulator_dev*regulator_register(const regulator_desc*desc,const regulator_config*config){
	regulator_dev*rdev;
	regulator_dev*stack[REGULATOR_MAX_DEPTH];
	char*dt_name;
	int r;
	if(unlikely(!desc||!desc->name||!*desc->name||!config||!config->dev))EPRET(EINVAL);
	if(unlikely(!(rdev=zalloc(sizeof(*rdev)))))EPRET(ENOMEM);
	rdev->desc=desc;
	rdev->dev=config->dev;
	rdev->of_node=config->of_node?*config->of_node:config->dev->of;
	rdev->supply_of_node=config->supply_of_node?
		*config->supply_of_node:rdev->of_node;
	/*
	 * A device-tree node is optional.  Providers created from a synthetic or
	 * firmware-less device keep a zeroed of_node; every of_* accessor below
	 * fails safely on one, and same_node() never matches it.
	 */
	dt_name=of_read_string(&rdev->of_node,"regulator-name",NULL);
	rdev->name=dt_name?:desc->name;
	rdev->driver_data=config->driver_data;
	mutex_init(&rdev->lock,"regulator");
	read_constraints(rdev,config);
	if(rdev->constraints.min_uV&&rdev->constraints.max_uV&&rdev->constraints.min_uV>rdev->constraints.max_uV){
		free(rdev);
		EPRET(EINVAL);
	}
	if(rdev->constraints.min_uA&&rdev->constraints.max_uA&&rdev->constraints.min_uA>rdev->constraints.max_uA){
		free(rdev);
		EPRET(EINVAL);
	}
	if(rdev->constraints.min_uA>INT_MAX||rdev->constraints.max_uA>INT_MAX){
		free(rdev);
		EPRET(ERANGE);
	}
	spinlock_lock(&regulator_lock);
	if(find_rdev_by_node_locked(&rdev->of_node)||find_rdev_by_name_locked(rdev->name))
		r=EEXIST;
	else if(list_obj_add_new(&regulators,rdev))r=errno?:ENOMEM;
	else r=0,rdev->registered=true;
	spinlock_unlock(&regulator_lock);
	if(r){
		free(rdev);
		EPRET(r);
	}
	if(desc->supply_name&&(r=resolve_parent(rdev))&&r!=EPROBE_DEFER){
		regulator_unregister(rdev);
		EPRET(r);
	}
	/* The rail stays usable at whatever voltage firmware left it. */
	if((r=apply_voltage_constraints(rdev))!=0)dev_warn(
		rdev->dev,"%s: cannot apply %u-%u uV: %s",rdev->name,
		rdev->constraints.min_uV,rdev->constraints.max_uV,strerror(r)
	);
	if((r=regulator_sysfs_add(rdev))!=0){
		(void)regulator_unregister(rdev);
		EPRET(r);
	}
	if(rdev->constraints.boot_on||rdev->constraints.always_on){
		memzero(stack,sizeof(stack));
		if((r=enable_rdev(rdev,stack,0))){
			/*
			 * Bus children are not platform devices and therefore do not
			 * participate in the platform deferred-probe loop.  Firmware has
			 * already left boot/always-on rails enabled, so publish the rail
			 * while its input provider is still coming up.  Its own enable
			 * and voltage request follow once the supply registers, or at
			 * the next consumer enable, whichever comes first.
			 */
			if(r==EPROBE_DEFER){
				rdev->use_count=1;
				__atomic_store_n(&rdev->enable_deferred,true,__ATOMIC_RELEASE);
				regulator_ipcbus_register(rdev);
				errno=0;
				return rdev;
			}
			regulator_unregister(rdev);
			EPRET(r);
		}
	}
	retry_deferred_enables();
	regulator_ipcbus_register(rdev);
	errno=0;
	return rdev;
}

int regulator_bulk_unregister(regulator_dev*const*rdevs,size_t count){
	regulator_dev*rdev;
	list_ext*l;
	size_t i,j;
	int r=0;
	if(unlikely((count&&!rdevs)))return EINVAL;
	if(!count)return 0;
	/*
	 * open_count is the lifetime gate for every consumer operation.  Holding
	 * regulator_lock while checking it, provider dependencies and the whole set
	 * prevents a consumer from appearing between preflight and unpublication.
	 */
	spinlock_lock(&regulator_lock);
	for(i=0;i<count;i++){
		if(!(rdev=rdevs[i])){
			r=EINVAL;
			break;
		}
		for(j=0;j<i;j++)if(rdevs[j]==rdev)break;
		if(j<i){
			r=EINVAL;
			break;
		}
		if(!rdev->registered){
			r=ENOENT;
			break;
		}
		if (rdev->open_count || rdev->use_count || rdev->load_uA || rdev->notifiers) {
			r=EBUSY;
			break;
		}
	}
	/* A child keeps a direct supply pointer.  Permit an atomic parent/child
	 * teardown, but never leave a published child pointing at freed storage. */
	if(!r&&(l=list_first_ext(regulators)))do{
		LIST_DATA_DECLARE(child,l,regulator_dev*);
		if(
			child&&child->registered&&child->supply&&
			rdev_in_set(child->supply,rdevs,count)&&!rdev_in_set(child,rdevs,count)
		){
			r=EBUSY;
			break;
		}
	}while((l=list_next_ext(l)));
	/* Consumer lookup skips these rails while their files drain below. */
	if(!r)for(i=0;i<count;i++)rdevs[i]->registered=false;
	spinlock_unlock(&regulator_lock);
	if(r)return r;
	for(i=0;i<count;i++){
		if((r=regulator_sysfs_withdraw(rdevs[i]))!=0){
			size_t failed=i;
			while(i<failed)(void)regulator_sysfs_restore(rdevs[i++]);
			spinlock_lock(&regulator_lock);
			for(j=0;j<count;j++)rdevs[j]->registered=true;
			spinlock_unlock(&regulator_lock);
			return r;
		}
	}
	for(i=0;i<count;i++)regulator_ipcbus_unregister(rdevs[i]);
	spinlock_lock(&regulator_lock);
	for(i=0;i<count;i++)list_obj_del_data(&regulators,rdevs[i],NULL);
	spinlock_unlock(&regulator_lock);
	for(i=0;i<count;i++){
		regulator_sysfs_discard(rdevs[i]);
		free(rdevs[i]);
	}
	return 0;
}

int regulator_unregister(regulator_dev*rdev){
	if(unlikely(!rdev))return EINVAL;
	return regulator_bulk_unregister(&rdev,1);
}

void*regulator_get_drvdata(regulator_dev*rdev){
	if(unlikely(!rdev)){
		errno=EINVAL;
		return NULL;
	}
	return rdev->driver_data;
}

device*regulator_get_device(regulator_dev*rdev){
	return rdev?rdev->dev:NULL;
}

const regulator_desc*regulator_get_desc(regulator_dev*rdev){
	return rdev?rdev->desc:NULL;
}

static regulator*get_common(device*consumer,const of_node*node,const char*id,bool optional){
	regulator_dev*rdev=NULL;
	of_node provider={0},binding_node={0};
	bool have_provider=false,described=false;
	regulator*reg;
	int r;
	if(unlikely(!id||!*id))EPRET(EINVAL);
	/*
	 * Only firmware can describe an "<id>-supply" phandle.  A consumer
	 * without a device-tree node therefore resolves by rail name, exactly
	 * like a lookup with no consumer at all, instead of failing outright.
	 */
	if(node||consumer){
		const of_node*binding=node?:&consumer->of;
		if(has_of_node(binding)){
			r=lookup_supply_node(binding,id,&provider,&described);
			binding_node=*binding;
			if(r){
				if(optional&&r==ENOENT){
					errno=ENODEV;
					return NULL;
				}
				EPRET(r);
			}
			have_provider=true;
		}
	}
	spinlock_lock(&regulator_lock);
	rdev=have_provider?find_rdev_by_node_locked(&provider):
		find_rdev_by_name_locked(id);
	if(rdev)rdev->open_count++;
	spinlock_unlock(&regulator_lock);
	if(described&&!rdev)machine_description_supply_status(&binding_node,id,"pending");
	if(!rdev){
		if(have_provider)device_defer_supplier(consumer,&provider,"regulator-supply");
		EPRET(have_provider?EPROBE_DEFER:(optional?ENODEV:EPROBE_DEFER));
	}
	if(unlikely(!(reg=zalloc(sizeof(*reg))))){
		spinlock_lock(&regulator_lock);
		if(rdev->open_count)rdev->open_count--;
		spinlock_unlock(&regulator_lock);
		EPRET(ENOMEM);
	}
	reg->rdev=rdev,reg->consumer=consumer;
	mutex_init(&reg->enable_lock,"regulator-enable");
	mutex_lock_uninterruptible(&rdev->lock);
	reg->next=rdev->consumers;
	rdev->consumers=reg;
	mutex_unlock(&rdev->lock);
	/* Bound only once the consumer holds a handle. */
	if(described)machine_description_supply_status(&binding_node,id,"bound");
	errno=0;
	return reg;
}

regulator*regulator_get(device*consumer,const char*id){
	return get_common(consumer,NULL,id,false);
}

regulator*regulator_get_optional(device*consumer,const char*id){
	return get_common(consumer,NULL,id,true);
}

regulator*regulator_get_from_node(device*consumer,const of_node*node,const char*id){
	if(unlikely(!consumer||!node))EPRET(EINVAL);
	return get_common(consumer,node,id,false);
}

regulator*regulator_get_optional_from_node(device*consumer,const of_node*node,const char*id){
	if(unlikely(!consumer||!node))EPRET(EINVAL);
	return get_common(consumer,node,id,true);
}

int regulator_put_checked(regulator *reg)
{
	int r;

	if (!reg)
		return 0;
	if (!reg->rdev)
		return EINVAL;
	if (reg->load_uA) {
		r = regulator_set_load(reg, 0);
		if (r)
			return r;
	}
	if(reg->voltage_set&&(r=regulator_set_voltage(reg,0,INT_MAX)))return r;
	mutex_lock_uninterruptible(&reg->rdev->lock);
	regulator**link=&reg->rdev->consumers;
	while(*link&&*link!=reg)link=&(*link)->next;
	if(*link)*link=reg->next;
	mutex_unlock(&reg->rdev->lock);
	spinlock_lock(&regulator_lock);
	if (!reg->rdev->open_count) {
		spinlock_unlock(&regulator_lock);
		return EINVAL;
	}
	reg->rdev->open_count--;
	spinlock_unlock(&regulator_lock);
	free(reg);
	return 0;
}

void regulator_put(regulator *reg) { (void)regulator_put_checked(reg); }

int regulator_enable(regulator*reg){
	regulator_dev*stack[REGULATOR_MAX_DEPTH];
	int r;
	if(unlikely(!reg||!reg->rdev))return EINVAL;
	if((r=mutex_lock_uninterruptible(&reg->enable_lock))!=0)return r;
	mutex_lock_uninterruptible(&reg->rdev->lock);
	if(reg->enable_count){
		reg->enable_count++;
		mutex_unlock(&reg->rdev->lock);
		mutex_unlock(&reg->enable_lock);
		regulator_ipcbus_changed(reg->rdev);
		return 0;
	}
	mutex_unlock(&reg->rdev->lock);
	memzero(stack,sizeof(stack));
	if(!(r=enable_rdev(reg->rdev,stack,0))){
		mutex_lock_uninterruptible(&reg->rdev->lock);
		reg->enable_count=1;
		mutex_unlock(&reg->rdev->lock);
		regulator_ipcbus_changed(reg->rdev);
	}
	mutex_unlock(&reg->enable_lock);
	return r;
}

int regulator_disable(regulator*reg){
	regulator_dev*stack[REGULATOR_MAX_DEPTH];
	int r;
	if(unlikely(!reg||!reg->rdev))return EINVAL;
	if((r=mutex_lock_uninterruptible(&reg->enable_lock))!=0)return r;
	memzero(stack,sizeof(stack));
	if(!(r=regulator_disable_rdev_internal(reg->rdev,stack,0,reg)))
		regulator_ipcbus_changed(reg->rdev);
	mutex_unlock(&reg->enable_lock);
	return r;
}

int regulator_is_enabled(regulator*reg){
	const regulator_ops*ops;
	int r;
	if(unlikely(!reg||!reg->rdev))return -EINVAL;
	mutex_lock_uninterruptible(&reg->rdev->lock);
	ops=reg->rdev->desc->ops;
	if(ops&&ops->is_enabled)r=ops->is_enabled(reg->rdev);
	else r=reg->rdev->use_count?1:0;
	mutex_unlock(&reg->rdev->lock);
	return r;
}

int regulator_count_voltages(regulator*reg){
	if(unlikely(!reg||!reg->rdev))return -EINVAL;
	return reg->rdev->desc->n_voltages>INT_MAX?-ERANGE:(int)reg->rdev->desc->n_voltages;
}

int regulator_list_voltage(regulator*reg,unsigned selector){
	if(unlikely(!reg||!reg->rdev))return -EINVAL;
	return regulator_voltage_at(reg->rdev,selector);
}

int regulator_get_voltage_sel(regulator*reg){
	const regulator_ops*ops;
	int r;
	if(unlikely(!reg||!reg->rdev))return -EINVAL;
	mutex_lock_uninterruptible(&reg->rdev->lock);
	ops=reg->rdev->desc->ops;
	if(ops&&ops->get_voltage_sel)
		r=ops->get_voltage_sel(reg->rdev);
	else r=reg->rdev->desc->n_voltages==1?0:-ENOTSUP;
	mutex_unlock(&reg->rdev->lock);
	return r;
}
