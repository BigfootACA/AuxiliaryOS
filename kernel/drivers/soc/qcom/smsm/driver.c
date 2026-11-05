/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm SMSM device-tree parsing and driver lifecycle. */

#define TAG "qcom-smsm"
#include"qcom-smsm.h"

static int smsm_find_local_node(qcom_smsm*smsm,of_node*out){
	int child,found=-1;
	if(unlikely(!smsm||!out||!smsm->tree))return EINVAL;
	fdt_for_each_subnode(child,smsm->tree,smsm->dev->of.node){
		of_node node={
			.fdt=smsm->dev->of.fdt,
			.node=child,
		};
		uint32_t id;
		if(!fdt_is_enabled(smsm->tree,child)||!fdt_getprop(smsm->tree,child,"#qcom,smem-state-cells",NULL))continue;
		if(found>=0)return EEXIST;
		if(of_read_u32(&node,"reg",&id)!=0||id!=smsm->local_host)return EINVAL;
		found=child;
	}
	if(found<0)return ENOENT;
	*out=(of_node){
		.fdt=smsm->dev->of.fdt,
		.node=found,
	};
	return 0;
}

static int smsm_parse_entries(qcom_smsm*smsm){
	int child;
	fdt_for_each_subnode(child,smsm->tree,smsm->dev->of.node){
		of_node node={
			.fdt=smsm->dev->of.fdt,
			.node=child,
		};
		smsm_entry*entry;
		uint32_t id;
		int length,r;
		if(!fdt_is_enabled(smsm->tree,child)||!fdt_getprop(smsm->tree,child,"interrupt-controller",NULL))continue;
		if(of_read_u32(&node,"reg",&id)!=0||id>=smsm->num_entries||id==smsm->local_host)return EINVAL;
		entry=&smsm->entries[id];
		if(entry->configured)return EEXIST;
		entry->smsm=smsm;
		entry->of_node=child;
		entry->remote_state=smsm->states+(size_t)id*sizeof(uint32_t);
		entry->subscription=smsm->intr_mask+(size_t)id*smsm->num_hosts*sizeof(uint32_t);
		length=snprintf(entry->label,sizeof(entry->label),"qcom-smsm:%u",id);
		if(length<0||length>=(int)sizeof(entry->label))return EOVERFLOW;
		spinlock_init(&entry->lock);
		device_trace_probe(smsm->dev,entry->label);
		device_trace_probe(smsm->dev,"smsm-clear-subscription");
		smsm_clear_subscription(entry);
		device_trace_probe(smsm->dev,"smsm-inbound-irq");
		if((r=smsm_create_inbound(smsm,entry,&node))!=0)return r;
		entry->configured=true;
	}
	return 0;
}

static void smsm_free_context(qcom_smsm*smsm){
	if(!smsm)return;
	free(smsm->hosts);
	free(smsm->entries);
	smsm->hosts=NULL;
	smsm->entries=NULL;
	smsm->states=NULL;
	smsm->intr_mask=NULL;
	smsm->local_state=NULL;
	smsm->subscription=NULL;
}

static void smsm_probe_cleanup(qcom_smsm*smsm){
	if(!smsm)return;
	__atomic_store_n(&smsm->removing,true,__ATOMIC_RELEASE);
	if(smsm->state){
		qcom_smem_state_unregister(smsm->state);
		smsm->state=NULL;
	}
	if(smsm->entries)for(unsigned id=0;id<smsm->num_entries;id++)
		(void)smsm_unregister_parent(&smsm->entries[id]);
	if(smsm->entries)for(unsigned id=0;id<smsm->num_entries;id++)
		(void)smsm_remove_domain(&smsm->entries[id]);
	if(smsm->entries)for(unsigned id=0;id<smsm->num_entries;id++)
		if(smsm->entries[id].configured)smsm_clear_subscription(&smsm->entries[id]);
	smsm_release_hosts(smsm);
	smsm_free_context(smsm);
}

static void smsm_restore_interfaces(qcom_smsm*smsm){
	for(unsigned id=0;id<smsm->num_entries;id++)if(smsm->entries[id].configured&&smsm_restore_inbound(&smsm->entries[id])!=0)
		dev_err(smsm->dev,"failed to restore SMSM entry %u",id);
}

static int qcom_smsm_probe(device*dev){
	qcom_smsm*smsm;
	of_node local_node;
	int count,r;
	if(unlikely(!dev||!(smsm=dev->data)))return EINVAL;
	memzero(smsm,sizeof(*smsm));
	smsm->dev=dev;
	smsm->tree=of_node_get_fdt(&dev->of);
	if(!smsm->tree)return ENODEV;
	if(!qcom_smem_is_available())return EPROBE_DEFER;
	spinlock_init(&smsm->lock);
	device_trace_probe(dev,"smsm-layout");
	if((r=smsm_read_layout(smsm))!=0)return r;
	count=of_count_u32(&dev->of,"qcom,local-host");
	if(count>0){
		if(count!=1)return EINVAL;
		if((r=of_read_u32(&dev->of,"qcom,local-host",&smsm->local_host))!=0)return r;
	}
	if(smsm->local_host>=smsm->num_hosts||smsm->local_host>=smsm->num_entries)return EINVAL;
	device_trace_probe(dev,"smsm-local-node");
	if((r=smsm_find_local_node(smsm,&local_node))!=0)return r;
	device_trace_probe(dev,"smsm-allocate-context");
	if((r=smsm_allocate_context(smsm))!=0)return r;
	device_trace_probe(dev,"smsm-host-transports");
	if((r=smsm_setup_hosts(smsm))!=0)goto fail;
	device_trace_probe(dev,"smsm-shared-memory");
	if((r=smsm_acquire_shared_memory(smsm))!=0)goto fail;
	device_trace_probe(dev,"smsm-state-register");
	smsm->state=qcom_smem_state_register(&local_node,&smsm_state_ops,smsm);
	if(!smsm->state){
		r=errno?:ENOMEM;
		goto fail;
	}
	device_trace_probe(dev,"smsm-entries");
	if((r=smsm_parse_entries(smsm))!=0)goto fail;
	__atomic_store_n(&smsm->removing,false,__ATOMIC_RELEASE);
	dev_info(dev,"Qualcomm SMSM with %u entries and %u hosts",smsm->num_entries,smsm->num_hosts);
	return 0;
fail:
	device_trace_probe(dev,"smsm-probe-cleanup");
	smsm_probe_cleanup(smsm);
	return r;
}

static int qcom_smsm_remove(device*dev){
	qcom_smsm*smsm=dev?dev->data:NULL;
	int r;
	if(unlikely(!smsm||!smsm->entries||!smsm->hosts))return EINVAL;
	if(__atomic_exchange_n(&smsm->removing,true,__ATOMIC_ACQ_REL))return EBUSY;
	for(unsigned id=0;id<smsm->num_entries;id++)if((r=smsm_unregister_parent(&smsm->entries[id]))!=0)goto restore;
	for(unsigned id=0;id<smsm->num_entries;id++)if((r=smsm_remove_domain(&smsm->entries[id]))!=0)goto restore;
	for(unsigned id=0;id<smsm->num_entries;id++)if(smsm->entries[id].configured)smsm_clear_subscription(&smsm->entries[id]);
	if(smsm->state)qcom_smem_state_unregister(smsm->state);
	smsm->state=NULL;
	smsm_release_hosts(smsm);
	smsm_free_context(smsm);
	return 0;
restore:
	smsm_restore_interfaces(smsm);
	__atomic_store_n(&smsm->removing,false,__ATOMIC_RELEASE);
	return r;
}

static const of_match qcom_smsm_matches[]={
	{"qcom,smsm",NULL},{NULL,NULL},
};

static driver qcom_smsm_driver={
	.id="qcom-smsm",
	.name="Qualcomm Shared Memory State Machine",
	.type=DRIVER_INTC,
	.data_size=sizeof(qcom_smsm),
	.probe=qcom_smsm_probe,
	.remove=qcom_smsm_remove,
	.of=(of_match*)qcom_smsm_matches,
	.features={.irq=true},
};

REGISTER_DRIVER(qcom_smsm_driver);
