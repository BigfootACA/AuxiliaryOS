// SPDX-License-Identifier: LGPL-3.0-or-later
/* Thermal API and IRQ lifecycle shared by Qualcomm TSENS generations. */

#define TAG "qcom-tsens-v2"
#include"tsens.h"

static bool tsens_owns_channel(thermal_device*thermal,unsigned channel){
	qcom_tsens*tsens=thermal?thermal->private:NULL;
	return tsens&&channel<TSENS_MAX_SENSORS&&!!(tsens->sensor_mask&BIT(channel));
}

static int tsens_read_temperature(
	thermal_device*thermal,unsigned channel,int*millidegrees
){
	qcom_tsens*tsens=thermal?thermal->private:NULL;
	unsigned sensor;
	int r;
	if(unlikely(!tsens||!millidegrees))return EINVAL;
	if((r=tsens_map_channel(tsens,channel,&sensor))!=0)return r;
	return tsens->variant->ops->get_temp(tsens,sensor,millidegrees);
}

static int tsens_set_high_trip(
	thermal_device*thermal,unsigned channel,int millidegrees
){
	qcom_tsens*tsens=thermal?thermal->private:NULL;
	unsigned sensor;
	int r;
	if(unlikely(!tsens))return EINVAL;
	if((r=tsens_map_channel(tsens,channel,&sensor))!=0)return r;
	if(!tsens->variant->ops->set_high_trip)return ENOTSUP;
	return tsens->variant->ops->set_high_trip(tsens,sensor,millidegrees);
}

static int tsens_set_trips(
	thermal_device*thermal,unsigned channel,int low,int high
){
	qcom_tsens*tsens=thermal?thermal->private:NULL;
	unsigned sensor;
	int r;
	if(unlikely(!tsens))return EINVAL;
	if((r=tsens_map_channel(tsens,channel,&sensor))!=0)return r;
	if(!tsens->variant->ops->set_trips)return ENOTSUP;
	return tsens->variant->ops->set_trips(tsens,sensor,low,high);
}

const thermal_ops tsens_thermal_ops={
	.owns_channel=tsens_owns_channel,
	.get_temp=tsens_read_temperature,
	.set_high_trip=tsens_set_high_trip,
	.set_trips=tsens_set_trips,
};

int tsens_map_channel(qcom_tsens*tsens,unsigned channel,unsigned*sensor){
	if(unlikely(!tsens||!sensor))return EINVAL;
	for(unsigned i=0;i<tsens->sensor_count;i++)
		if(tsens->sensor_ids[i]==channel){
			*sensor=channel;
			return 0;
		}
	return EINVAL;
}

bool tsens_uplow_irq(unsigned irq,void*arg){
	qcom_tsens*tsens=arg;
	uintn_t flags;
	bool handled;
	(void)irq;
	if(!tsens||!tsens->variant->ops->uplow_irq)return false;
	flags=spinlock_lock_irqsave(&tsens->lock);
	handled=tsens->variant->ops->uplow_irq(tsens);
	spinlock_unlock_irqrestore(&tsens->lock,flags);
	if(handled)thermal_device_update(&tsens->thermal);
	return handled;
}

bool tsens_critical_irq(unsigned irq,void*arg){
	qcom_tsens*tsens=arg;
	uintn_t flags;
	bool handled;
	(void)irq;
	if(!tsens||!tsens->variant->ops->critical_irq)return false;
	flags=spinlock_lock_irqsave(&tsens->lock);
	handled=tsens->variant->ops->critical_irq(tsens);
	spinlock_unlock_irqrestore(&tsens->lock,flags);
	if(handled)thermal_device_update(&tsens->thermal);
	return handled;
}

bool tsens_combined_irq(unsigned irq,void*arg){
	qcom_tsens*tsens=arg;
	uintn_t flags;
	bool handled=false;
	(void)irq;
	if(!tsens)return false;
	flags=spinlock_lock_irqsave(&tsens->lock);
	if(tsens->variant->ops->critical_irq)
		handled=tsens->variant->ops->critical_irq(tsens);
	if(tsens->variant->ops->uplow_irq)
		handled=tsens->variant->ops->uplow_irq(tsens)||handled;
	spinlock_unlock_irqrestore(&tsens->lock,flags);
	if(handled)thermal_device_update(&tsens->thermal);
	return handled;
}

static int tsens_irq_index(qcom_tsens*tsens,const char*name,const char*alias,unsigned*result){
	fdt tree=of_node_get_fdt(&tsens->dev->of);
	int index;
	if(unlikely(!tree||!name||!result))return EINVAL;
	index=fdt_stringlist_search(tree,tsens->dev->of.node,"interrupt-names",name);
	if(index<0&&alias)index=fdt_stringlist_search(tree,tsens->dev->of.node,"interrupt-names",alias);
	if(index<0)return index==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	*result=(unsigned)index;
	return 0;
}

int tsens_register_one_irq(
	qcom_tsens*tsens,unsigned slot,const char*name,const char*alias,irq_handler handler
){
	irq_type type;
	unsigned index;
	int r;
	if(unlikely(slot>=ARRAY_SIZE(tsens->irq)))return EINVAL;
	if((r=tsens_irq_index(tsens,name,alias,&index))!=0)return r;
	if((r=of_irq_get(&tsens->dev->of,(int)index,&tsens->irq[slot],&type))!=0)return r;
	if((r=irq_register(tsens->irq[slot],handler,tsens,name))!=0)return r;
	tsens->irq_registered[slot]=true;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(tsens->irq[slot],type))!=0){
		int cleanup=irq_unregister_handler(tsens->irq[slot],handler,tsens);
		if(cleanup&&cleanup!=ENOENT)return cleanup;
		tsens->irq_registered[slot]=false;
		return r;
	}
	irq_enable(tsens->irq[slot]);
	tsens->irq_count=MAX(tsens->irq_count,slot+1U);
	return 0;
}

int tsens_prepare_hardware(qcom_tsens*tsens){
	const qcom_tsens_ops*ops;
	int r;
	if(unlikely(!tsens||!(ops=tsens->variant->ops)||!ops->init||!ops->get_temp))
		return EINVAL;
	if((r=ops->init(tsens))!=0)return r;
	if(ops->calibrate&&(r=ops->calibrate(tsens))!=0)return r;
	return 0;
}

int tsens_cleanup(qcom_tsens*tsens){
	irq_handler handler;
	int r;
	if(!tsens)return EINVAL;
	if(tsens->thermal.registered&&(r=thermal_device_unregister(&tsens->thermal))!=0)
		return r;
	for(unsigned i=0;i<ARRAY_SIZE(tsens->irq_registered);i++){
		if(!tsens->irq_registered[i])continue;
		handler=tsens->variant->combined?tsens_combined_irq:
			(i?tsens_critical_irq:tsens_uplow_irq);
		if((r=irq_unregister_handler(tsens->irq[i],handler,tsens))!=0&&r!=ENOENT)
			return r;
		tsens->irq_registered[i]=false;
	}
	if(tsens->variant->ops->disable)tsens->variant->ops->disable(tsens);
	return 0;
}
