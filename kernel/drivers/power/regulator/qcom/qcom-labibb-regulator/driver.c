/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm LAB/IBB fault recovery and platform driver. */

#define TAG "qcom-labibb"
#include "qcom-labibb-regulator.h"
#include<kernel/core/of.h>

static void labibb_force_disable(labibb_rail*rail){
	int r;
	__atomic_store_n(&rail->requested_enabled,false,__ATOMIC_RELEASE);
	if((r=mutex_lock(&rail->chip->io_lock))!=0)return;
	r=labibb_update_rail(rail,REG_LABIBB_ENABLE_CTL,rail->info->enable_mask,0);
	mutex_unlock(&rail->chip->io_lock);
	if(r)dev_error(rail->chip->dev,"failed to disable faulted %s: %s",rail->info->name,strerror(r));
}

static void labibb_recover_sc(qcom_labibb*chip){
	int status=EIO,r;
	for(unsigned i=0;i<LABIBB_RAIL_COUNT;i++)
		if(chip->rails[i].irq_registered[LABIBB_IRQ_SC])
			irq_disable(chip->rails[i].irq[LABIBB_IRQ_SC]);
	for(unsigned attempt=0;attempt<LABIBB_MAX_SC_COUNT;attempt++){
		if(labibb_stopping(chip))return;
		// asleep, not spinning: msleep would hold the CPU for the whole wait
		task_msleep(LABIBB_SC_RECOVERY_MS);
		if(labibb_stopping(chip))return;
		status=labibb_check_sc(chip);
		if(status)continue;
		for(unsigned i=0;i<LABIBB_RAIL_COUNT;i++){
			labibb_rail*rail=&chip->rails[i];
			if(!__atomic_load_n(&rail->requested_enabled,__ATOMIC_ACQUIRE))
				continue;
			if((r=mutex_lock(&chip->io_lock))!=0){
				status=r;
				break;
			}
			r=labibb_enable_locked(rail);
			mutex_unlock(&chip->io_lock);
			if(r){
				status=r;
				break;
			}
		}
		if(!status){
			labibb_enable_sc_irqs(chip);
			return;
		}
	}
	dev_error(chip->dev,"persistent LAB/IBB short circuit; rails disabled");
	for(unsigned i=0;i<LABIBB_RAIL_COUNT;i++)
		if(__atomic_load_n(&chip->rails[i].requested_enabled,__ATOMIC_ACQUIRE))
			labibb_force_disable(&chip->rails[i]);
}

static void labibb_recover_ocp(labibb_rail*rail){
	qcom_labibb*chip=rail->chip;
	int status=EIO,r;
	(void)labibb_ocp_hw(rail,false);
	for(unsigned attempt=0;attempt<LABIBB_MAX_OCP_COUNT;attempt++){
		if(labibb_stopping(chip))return;
		status=labibb_check_ocp(rail);
		if(!status){
			r=labibb_ocp_hw(rail,true);
			if(!r){
				if(!labibb_stopping(chip))
					irq_enable(rail->irq[LABIBB_IRQ_OCP]);
				return;
			}
			status=r;
		}
		task_msleep(LABIBB_OCP_RECOVERY_MS);
	}
	dev_error(chip->dev,"persistent %s over-current; regulator disabled",rail->info->name);
	labibb_force_disable(rail);
	if(!labibb_stopping(chip))irq_enable(rail->irq[LABIBB_IRQ_OCP]);
}

static int labibb_worker(void*argument){
	qcom_labibb*chip=argument;
	uint32_t events;
	uintn_t flags;
	int r;
	for(;;){
		flags=spinlock_lock_irqsave(&chip->event_lock);
		while(!chip->pending_events&&!chip->stopping){
			r=wait_queue_wait_guarded_irqsave(&chip->event_wait,&chip->event_lock,&flags);
			if(r&&r!=EINTR){
				spinlock_unlock_irqrestore(&chip->event_lock,flags);
				return r;
			}
		}
		if(chip->stopping){
			spinlock_unlock_irqrestore(&chip->event_lock,flags);
			break;
		}
		events=chip->pending_events;
		chip->pending_events=0;
		spinlock_unlock_irqrestore(&chip->event_lock,flags);
		if(events&LABIBB_EVENT_SC)labibb_recover_sc(chip);
		if(events&LABIBB_EVENT_LAB_OCP)labibb_recover_ocp(&chip->rails[0]);
		if(events&LABIBB_EVENT_IBB_OCP)labibb_recover_ocp(&chip->rails[1]);
	}
	return 0;
}

static bool labibb_irq(unsigned irq,void*argument){
	labibb_rail*rail=argument;
	qcom_labibb*chip;
	uint32_t event;
	uintn_t flags;
	if(unlikely(!rail||(chip=rail->chip)==NULL||labibb_stopping(chip)))
		return false;
	if(rail->irq_registered[LABIBB_IRQ_SC]&&irq==rail->irq[LABIBB_IRQ_SC])event=LABIBB_EVENT_SC;
	else if(rail->irq_registered[LABIBB_IRQ_OCP]&&irq==rail->irq[LABIBB_IRQ_OCP])
		event=rail==&chip->rails[0]?
			LABIBB_EVENT_LAB_OCP:LABIBB_EVENT_IBB_OCP;
	else return false;
	irq_disable(irq);
	flags=spinlock_lock_irqsave(&chip->event_lock);
	chip->pending_events|=event;
	wait_queue_wake_all(&chip->event_wait);
	spinlock_unlock_irqrestore(&chip->event_lock,flags);
	return true;
}

static int labibb_irq_index(labibb_rail*rail,const char*name){
	fdt tree=of_node_get_fdt(&rail->node);
	int index;
	if(!tree||(index=fdt_stringlist_search(tree,rail->node.node,"interrupt-names",name))<0)return ENOENT;
	return index;
}

static int labibb_register_irq(labibb_rail*rail,unsigned slot,const char*name,bool optional){
	irq_type type;
	int index,r;
	if(unlikely(!rail||slot>=LABIBB_IRQ_COUNT))return EINVAL;
	if((index=labibb_irq_index(rail,name))<0){
		if(optional)return 0;
		return ENOENT;
	}
	if((r=of_irq_get(&rail->node,index,&rail->irq[slot],&type))!=0)return r;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(rail->irq[slot],type))!=0&&r!=ENOTSUP)return r;
	if((r=irq_register(rail->irq[slot],labibb_irq,rail,name))!=0)return r;
	rail->irq_registered[slot]=true;
	irq_enable(rail->irq[slot]);
	return 0;
}

static int labibb_configure_ocp(labibb_rail*rail){
	irq_type type;
	int index,r;
	uint8_t high,low;
	if(!labibb_property(&rail->node,"regulator-over-current-protection"))
		return 0;
	if((index=labibb_irq_index(rail,"ocp"))<0)return ENOENT;
	if((r=of_irq_get(&rail->node,index,&rail->irq[LABIBB_IRQ_OCP],&type))!=0)
		return r;
	high=type==IRQ_TYPE_LEVEL_HIGH?LABIBB_INT_VREG_OK:0;
	low=type==IRQ_TYPE_LEVEL_LOW?LABIBB_INT_VREG_OK:0;
	if(!high&&!low)return EINVAL;
	if((r=mutex_lock(&rail->chip->io_lock))!=0)return r;
	r=labibb_update_rail(rail,REG_LABIBB_INT_SET_TYPE,LABIBB_INT_VREG_OK,0);
	if(!r)r=labibb_update_rail(rail,REG_LABIBB_INT_POLARITY_HIGH,LABIBB_INT_VREG_OK,high);
	if(!r)r=labibb_update_rail(rail,REG_LABIBB_INT_POLARITY_LOW,LABIBB_INT_VREG_OK,low);
	mutex_unlock(&rail->chip->io_lock);
	if(r)return r;
	rail->ocp_configured=true;
	if((r=labibb_ocp_hw(rail,true))!=0)return r;
	return labibb_register_irq(rail,LABIBB_IRQ_OCP,"ocp",false);
}

static bool labibb_node_name_matches(const char*node_name,const char*rail_name){
	size_t length;
	if(unlikely(!node_name||!rail_name))return false;
	if(!strncmp(node_name,"qcom,",5))node_name+=5;
	length=strcspn(node_name,"@");
	return strlen(rail_name)==length&&!strncmp(node_name,rail_name,length);
}

static int labibb_find_rail_node(fdt tree,int parent,const char*name){
	int node=of_subnode_offset(tree,parent,name);
	if(node>=0)return node;
	for(node=fdt_first_subnode(tree,parent);node>=0;node=fdt_next_subnode(tree,node))
		if(labibb_node_name_matches(fdt_get_name(tree,node,NULL),name))return node;
	return -ENOENT;
}

static int labibb_find_nodes(qcom_labibb*chip){
	fdt tree=of_node_get_fdt(&chip->dev->of);
	uint32_t base;
	int node;
	if(!tree)return ENODEV;
	for(unsigned i=0;i<LABIBB_RAIL_COUNT;i++){
		node=labibb_find_rail_node(tree,chip->dev->of.node,labibb_infos[i].name);
		if(node<0)return ENOENT;
		chip->rails[i].node=chip->dev->of;
		chip->rails[i].node.node=node;
		chip->rails[i].node.match=NULL;
		if(!of_is_enabled(&chip->rails[i].node))return ENODEV;
		chip->rails[i].base=labibb_infos[i].base;
		if(fdt_getprop_u32(tree,node,"reg",0,&base)>=0){
			if(base>UINT16_MAX)return ERANGE;
			chip->rails[i].base=(uint16_t)base;
		}
	}
	return 0;
}

static int labibb_register_regulators(qcom_labibb*chip){
	regulator_config config;
	int r;
	for(unsigned i=0;i<LABIBB_RAIL_COUNT;i++){
		labibb_rail*rail=&chip->rails[i];
		rail->chip=chip;
		rail->info=&labibb_infos[i];
		if((r=labibb_configure_rail(rail))!=0)return r;
		rail->desc=(regulator_desc){
			.name=rail->info->name,
			.ops=&labibb_ops,
			.n_voltages=rail->info->voltages,
			.min_uV=rail->info->min_uv,
			.uV_step=rail->info->step_uv,
		};
		config=(regulator_config){
			.dev=chip->dev,
			.of_node=&rail->node,
			.supply_of_node=&chip->dev->of,
			.driver_data=rail,
		};
		if(!(rail->rdev=regulator_register(&rail->desc,&config)))
			{
				int error=errno;
				return error?error:EIO;
			}
		chip->rdevs[i]=rail->rdev;
	}
	return 0;
}

static int labibb_start_worker(qcom_labibb*chip){
	int r;
	chip->worker=task_create_kernel_ex("qcom-labibb-recovery",labibb_worker,chip,TASK_PRIORITY_DEFAULT,false);
	if(!chip->worker){
		int error=errno;
		return error?error:ENOMEM;
	}
	if((r=task_start(chip->worker))!=0){
		task_free(chip->worker);
		chip->worker=NULL;
		return r;
	}
	return 0;
}

static int labibb_register_irqs(qcom_labibb*chip){
	int r;
	for(unsigned i=0;i<LABIBB_RAIL_COUNT;i++){
		const char*name="sc-err";
		if(chip->downstream_binding)name=i?"ibb-sc-err":"lab-sc-err";
		if((r=labibb_register_irq(&chip->rails[i],LABIBB_IRQ_SC,name,chip->downstream_binding))!=0)return r;
		if((r=labibb_configure_ocp(&chip->rails[i]))!=0)return r;
	}
	return 0;
}

static int labibb_stop(qcom_labibb*chip){
	int first=0,r;
	uintn_t flags;
	if(!chip)return EINVAL;
	flags=spinlock_lock_irqsave(&chip->event_lock);
	__atomic_store_n(&chip->stopping,true,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&chip->event_lock,flags);
	for(unsigned i=LABIBB_RAIL_COUNT;i>0;i--){
		labibb_rail*rail=&chip->rails[i-1U];
		for(unsigned slot=LABIBB_IRQ_COUNT;slot>0;slot--){
			unsigned at=slot-1U;
			if(!rail->irq_registered[at])continue;
			irq_disable(rail->irq[at]);
			r=irq_unregister_handler(rail->irq[at],labibb_irq,rail);
			if(r==ENOENT)r=0;
			if(r&&!first)first=r;
			if(!r)rail->irq_registered[at]=false;
		}
	}
	wait_queue_wake_all(&chip->event_wait);
	if(chip->worker){
		do{
			r=task_join(chip->worker,NULL);
		}while(r==EINTR);
		if(r&&!first)first=r;
		if(!r)chip->worker=NULL;
	}
	for(unsigned i=0;i<LABIBB_RAIL_COUNT;i++)
		if(chip->rails[i].ocp_configured){
			r=labibb_ocp_hw(&chip->rails[i],false);
			if(r&&!first)first=r;
			if(!r)chip->rails[i].ocp_configured=false;
		}
	return first;
}

static int labibb_unregister_regulators(qcom_labibb*chip){
	int r;
	unsigned count=0;
	regulator_dev*registered[LABIBB_RAIL_COUNT];
	for(unsigned i=0;i<LABIBB_RAIL_COUNT;i++)
		if(chip->rails[i].rdev)registered[count++]=chip->rails[i].rdev;
	if(count&&(r=regulator_bulk_unregister(registered,count))!=0)return r;
	for(unsigned i=0;i<LABIBB_RAIL_COUNT;i++){
		chip->rails[i].rdev=NULL;
		chip->rdevs[i]=NULL;
	}
	return 0;
}

static int labibb_cleanup(qcom_labibb*chip){
	int r=labibb_stop(chip);
	if(r)return r;
	return labibb_unregister_regulators(chip);
}

static int labibb_probe(device*dev){
	qcom_labibb*chip;
	int r;
	if(unlikely(!dev||!(chip=dev->data)||!dev->of.match))return ENODEV;
	memzero(chip,sizeof(*chip));
	chip->dev=dev;
	chip->downstream_binding=of_is_compatible(&dev->of,"qcom,qpnp-labibb-regulator");
	mutex_init(&chip->io_lock,"qcom-labibb-io");
	spinlock_init(&chip->event_lock);
	chip->event_wait=(wait_queue)wait_queue_initiator("qcom-labibb-event");
	if((r=labibb_find_nodes(chip))!=0)goto fail;
	for(unsigned int i=0;i<LABIBB_RAIL_COUNT;i++)
		if((r=spmi_device_init_at(dev,&chip->spmi,chip->rails[i].base))!=0)goto fail;
	if((r=labibb_register_regulators(chip))!=0)goto fail;
	if((r=labibb_start_worker(chip))!=0)goto fail;
	if((r=labibb_register_irqs(chip))!=0)goto fail;
	dev_info(dev,"registered Qualcomm PMI8998 LAB/IBB regulators");
	return 0;
	fail:
	{
		int cleanup=labibb_cleanup(chip);
		if(cleanup)return cleanup;
		return r;
	}
}

static int labibb_remove(device*dev){
	qcom_labibb*chip=dev?dev->data:NULL;
	if(chip)return labibb_cleanup(chip);
	return EINVAL;
}

static of_match labibb_matches[]={
	{"qcom,pmi8998-lab-ibb",NULL},
	{"qcom,qpnp-labibb-regulator",NULL},
	{NULL,NULL},
};

static driver labibb_driver={
	.id="qcom-labibb",
	.name="Qualcomm LAB/IBB regulators",
	.type=DRIVER_REG,
	.data_size=sizeof(qcom_labibb),
	.probe=labibb_probe,
	.remove=labibb_remove,
	.of=labibb_matches,
};
REGISTER_DRIVER(labibb_driver);
