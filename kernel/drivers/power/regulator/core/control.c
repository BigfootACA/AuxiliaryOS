/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include "regulator-private.h"

static int notify_voltage_locked(regulator*reg,unsigned event,const regulator_voltage_change*change){
	regulator_notifier*notifier;
	int r;
	for(notifier=reg->rdev->notifiers;notifier;notifier=notifier->next){
		if(!notifier->registered||!notifier->notify)continue;
		r=notifier->notify(reg,event,change,notifier->data);
		if(r&&event==REGULATOR_EVENT_PRE_VOLTAGE_CHANGE)return r;
	}
	return 0;
}

static int regulator_set_voltage_range(
	regulator*reg,int min_uV,int max_uV
){
	const regulator_ops*ops;
	regulator_voltage_change change;
	int r,uv=INT_MAX,old_selector,old_uV,minimum=min_uV,maximum=max_uV,best=-1;
	if(unlikely(!reg||!reg->rdev||min_uV<0||max_uV<min_uV))return EINVAL;
	mutex_lock_uninterruptible(&reg->rdev->lock);
	for(regulator*peer=reg->rdev->consumers;peer;peer=peer->next){
		if(peer==reg||!peer->voltage_set)continue;
		minimum=MAX(minimum,peer->min_uV);
		maximum=MIN(maximum,peer->max_uV);
	}
	if(minimum>maximum){r=EINVAL;goto out;}
	for(unsigned i=0;i<reg->rdev->desc->n_voltages;i++){
		int candidate=regulator_voltage_at(reg->rdev,i);
		if(candidate<=0||candidate<minimum||candidate>maximum||
			!regulator_voltage_allowed(reg->rdev,candidate))continue;
		if(best<0||candidate<uv)best=(int)i,uv=candidate;
	}
	if(best<0){r=EINVAL;goto out;}
	ops=reg->rdev->desc->ops;
	if(ops&&ops->get_voltage_sel)
		old_selector=ops->get_voltage_sel(reg->rdev);
	else old_selector=reg->rdev->desc->n_voltages==1?0:-ENOTSUP;
	old_uV=old_selector>=0?regulator_voltage_at(reg->rdev,(unsigned)old_selector):old_selector;
	/* A rail that cannot tell, or has no vote yet, has no old voltage. */
	if(old_uV==-ENOTSUP)old_uV=0;
	if(old_uV<0){
		r=-old_uV;
		goto out;
	}
	change=(regulator_voltage_change){
		.old_uV=old_uV,
		.min_uV=min_uV,
		.max_uV=max_uV,
		.new_uV=uv,
	};
	r=notify_voltage_locked(
		reg,REGULATOR_EVENT_PRE_VOLTAGE_CHANGE,&change
	);
	if(r)goto out;
	if(ops&&ops->set_voltage_sel)
		r=ops->set_voltage_sel(reg->rdev,(unsigned)best);
	else r=best==0&&reg->rdev->desc->n_voltages==1?0:ENOTSUP;
	if(r)notify_voltage_locked(
		reg,REGULATOR_EVENT_ABORT_VOLTAGE_CHANGE,&change
	);
	else{
		reg->min_uV=min_uV,reg->max_uV=max_uV,reg->voltage_set=true;
		notify_voltage_locked(reg,REGULATOR_EVENT_VOLTAGE_CHANGE,&change);
	}
out:
	mutex_unlock(&reg->rdev->lock);
	if(!r)regulator_ipcbus_changed(reg->rdev);
	return r;
}

int regulator_set_voltage_sel(regulator*reg,unsigned selector){
	int uv;
	if(unlikely(!reg||!reg->rdev||selector>=reg->rdev->desc->n_voltages))return EINVAL;
	if((uv=regulator_voltage_at(reg->rdev,selector))<0)return -uv;
	if(uv<=0||!regulator_voltage_allowed(reg->rdev,uv))return EINVAL;
	return regulator_set_voltage_range(reg,uv,uv);
}

int regulator_get_voltage(regulator*reg){
	int selector;
	if((selector=regulator_get_voltage_sel(reg))<0)return selector;
	return regulator_list_voltage(reg,(unsigned)selector);
}

int regulator_set_voltage(regulator*reg,int min_uV,int max_uV){
	return regulator_set_voltage_range(reg,min_uV,max_uV);
}

int regulator_get_current_limit(regulator*reg){
	const regulator_ops*ops;
	int r;
	if(unlikely(!reg||!reg->rdev))return -EINVAL;
	mutex_lock_uninterruptible(&reg->rdev->lock);
	ops=reg->rdev->desc->ops;
	if(ops&&ops->get_current_limit)
		r=ops->get_current_limit(reg->rdev);
	else r=-ENOTSUP;
	mutex_unlock(&reg->rdev->lock);
	return r;
}

int regulator_set_current_limit(regulator*reg,int min_uA,int max_uA){
	const regulation_constraints*constraints;
	const regulator_ops*ops;
	int r;
	if(unlikely(!reg||!reg->rdev||min_uA<0||max_uA<min_uA))return EINVAL;
	constraints=&reg->rdev->constraints;
	if(constraints->min_uA&&min_uA<(int)constraints->min_uA)
		min_uA=(int)constraints->min_uA;
	if(constraints->max_uA&&max_uA>(int)constraints->max_uA)
		max_uA=(int)constraints->max_uA;
	if(max_uA<min_uA)return EINVAL;
	mutex_lock_uninterruptible(&reg->rdev->lock);
	ops=reg->rdev->desc->ops;
	if(ops&&ops->set_current_limit)
		r=ops->set_current_limit(reg->rdev,min_uA,max_uA);
	else r=ENOTSUP;
	mutex_unlock(&reg->rdev->lock);
	return r;
}

int regulator_register_notifier(regulator*reg,regulator_notifier*notifier){
	regulator_notifier*it;
	if(unlikely(!reg||!reg->rdev||!notifier||!notifier->notify))return EINVAL;
	mutex_lock_uninterruptible(&reg->rdev->lock);
	for(it=reg->rdev->notifiers;it;it=it->next)if(it==notifier)break;
	if(it||notifier->registered){
		mutex_unlock(&reg->rdev->lock);
		return EEXIST;
	}
	notifier->rdev=reg->rdev,notifier->next=reg->rdev->notifiers;
	reg->rdev->notifiers=notifier,notifier->registered=true;
	mutex_unlock(&reg->rdev->lock);
	return 0;
}

int regulator_unregister_notifier(regulator_notifier*notifier){
	regulator_notifier**at;
	regulator_dev*rdev;
	if(unlikely(!notifier||!(rdev=notifier->rdev)))return EINVAL;
	mutex_lock_uninterruptible(&rdev->lock);
	for(at=&rdev->notifiers;*at&&*at!=notifier;at=&(*at)->next);
	if(!*at){
		mutex_unlock(&rdev->lock);
		return ENOENT;
	}
	*at=notifier->next,notifier->next=NULL,notifier->rdev=NULL;
	notifier->registered=false;
	mutex_unlock(&rdev->lock);
	return 0;
}

int regulator_set_mode(regulator*reg,unsigned mode){
	const regulator_ops*ops;
	int r;
	if(unlikely(!reg||!reg->rdev||mode==REGULATOR_MODE_INVALID))return EINVAL;
	mutex_lock_uninterruptible(&reg->rdev->lock);
	ops=reg->rdev->desc->ops;
	if(ops&&ops->set_mode)
		r=ops->set_mode(reg->rdev,mode);
	else r=ENOTSUP;
	mutex_unlock(&reg->rdev->lock);
	return r;
}

int regulator_get_mode(regulator*reg){
	const regulator_ops*ops;
	unsigned mode;
	if(unlikely(!reg||!reg->rdev))return -EINVAL;
	mutex_lock_uninterruptible(&reg->rdev->lock);
	ops=reg->rdev->desc->ops;
	if(ops&&ops->get_mode)
		mode=ops->get_mode(reg->rdev);
	else mode=REGULATOR_MODE_INVALID;
	mutex_unlock(&reg->rdev->lock);
	if(!mode)return -ENOTSUP;
	if(mode>INT_MAX)return -ERANGE;
	return (int)mode;
}

int regulator_set_load(regulator *reg, int load_uA)
{
	const regulator_ops *ops;
	unsigned int mode;
	int output_uV, input_uV, total, r;

	if (!reg || !reg->rdev || load_uA < 0)
		return EINVAL;
	r = mutex_lock_uninterruptible(&reg->rdev->lock);
	if (r)
		return r;
	ops = reg->rdev->desc->ops;
	if (reg->load_uA > reg->rdev->load_uA) {
		r = EIO;
		goto out;
	}
	total = reg->rdev->load_uA - reg->load_uA;
	if (load_uA > INT_MAX - total) {
		r = EOVERFLOW;
		goto out;
	}
	total += load_uA;
	if (ops && ops->set_load) {
		r = ops->set_load(reg->rdev, total);
		goto done;
	}
	if (!ops || !ops->get_optimum_mode || !ops->set_mode) {
		r = ENOTSUP;
		goto out;
	}
	output_uV = reg->rdev->desc->fixed_uV ? (int)reg->rdev->desc->fixed_uV : 0;
	if (ops->get_voltage_sel) {
		int selector = ops->get_voltage_sel(reg->rdev);

		if (selector >= 0)
			output_uV = MAX(regulator_voltage_at(reg->rdev, (unsigned int)selector), 0);
	}
	input_uV = output_uV;
	if (reg->rdev->supply) {
		const regulator_ops *sops = reg->rdev->supply->desc->ops;

		if (sops && sops->get_voltage_sel) {
			int selector = sops->get_voltage_sel(reg->rdev->supply);

			if (selector >= 0)
				input_uV = MAX(regulator_voltage_at(reg->rdev->supply,
								    (unsigned int)selector), 0);
		}
	}
	mode = ops->get_optimum_mode(reg->rdev, input_uV, output_uV, total);
	r = mode ? ops->set_mode(reg->rdev, mode) : EINVAL;
done:
	if (!r) {
		reg->rdev->load_uA = total;
		reg->load_uA = load_uA;
	}
out:
	mutex_unlock(&reg->rdev->lock);
	return r;
}

int regulator_set_bypass(regulator*reg,bool enable){
	const regulator_ops*ops;
	int r;
	if(unlikely(!reg||!reg->rdev))return EINVAL;
	mutex_lock_uninterruptible(&reg->rdev->lock);
	ops=reg->rdev->desc->ops;
	if(ops&&ops->set_bypass)
		r=ops->set_bypass(reg->rdev,enable);
	else r=ENOTSUP;
	mutex_unlock(&reg->rdev->lock);
	return r;
}

int regulator_get_bypass(regulator*reg,bool*enable){
	const regulator_ops*ops;
	int r;
	if(unlikely(!reg||!reg->rdev||!enable))return EINVAL;
	mutex_lock_uninterruptible(&reg->rdev->lock);
	ops=reg->rdev->desc->ops;
	if(ops&&ops->get_bypass)
		r=ops->get_bypass(reg->rdev,enable);
	else r=ENOTSUP;
	mutex_unlock(&reg->rdev->lock);
	return r;
}
