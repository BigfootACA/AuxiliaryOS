/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm SPMI PMIC arbiter resource and driver registration. */

#define TAG "qcom-spmi-arb"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include "qcom-spmi-pmic-arb.h"
#include<kernel/soc/qcom/spmi-pmic-arb.h>

#define PMIC_ARB_IDENTITY_LIMIT 4U

/* What probed arbiters read, for describing them without touching hardware. */
static spinlock identity_lock=spinlock_initiator;
static struct{
	uint64_t core;
	uint32_t version;
	uint32_t features;
}identities[PMIC_ARB_IDENTITY_LIMIT];

static void pmic_arb_record_identity(const pmic_arb*arb){
	uintn_t flags=spinlock_lock_irqsave(&identity_lock);
	for(unsigned i=0;i<PMIC_ARB_IDENTITY_LIMIT;i++)if(!identities[i].core||identities[i].core==arb->core_phys){
		identities[i].core=arb->core_phys;
		identities[i].version=arb->version;
		identities[i].features=arb->features;
		break;
	}
	spinlock_unlock_irqrestore(&identity_lock,flags);
}

int qcom_spmi_pmic_arb_identity(uint64_t core,uint32_t*version,uint32_t*features){
	int error=ENOENT;
	uintn_t flags=spinlock_lock_irqsave(&identity_lock);
	for(unsigned i=0;i<PMIC_ARB_IDENTITY_LIMIT;i++)if(core&&identities[i].core==core){
		*version=identities[i].version;
		*features=identities[i].features;
		error=0;
		break;
	}
	spinlock_unlock_irqrestore(&identity_lock,flags);
	return error;
}

static device_mem*pmic_arb_nth_resource(device*dev,unsigned index){
	device_mem*resource=dev?dev->res:NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

static uint8_t*pmic_arb_map_resource(device*dev,of_node*node,const char*name,size_t*length){
	fdt tree=of_node_get_fdt(node);
	device_mem*resource;
	uint64_t base;
	uint64_t size;
	int index;
	if(length)*length=0;
	if(unlikely(!dev||!tree||!name||(index=fdt_stringlist_search(tree,node->node,"reg-names",name))<0))return NULL;
	if(node->node==dev->of.node)resource=pmic_arb_nth_resource(dev,(unsigned)index);
	else{
		if(!of_get_reg(node,index,&base,&size)||!size||size>(uint64_t)(uintn_t)-1)return NULL;
		for(resource=dev->res;resource;resource=resource->next)
			if(resource->real==base&&resource->length>=size)break;
		if(!resource)resource=device_mem_add_locked(dev,(uintptr_t)base,(uintn_t)size);
	}
	if(!resource)return NULL;
	if(length)*length=resource->length;
	return (uint8_t*)(uintptr_t)resource->base;
}

static int pmic_arb_bus_cleanup(pmic_arb_bus*bus){
	int r;
	if(!bus)return EINVAL;
	bus->cleanup_pending=true;
	if(bus->parent_irq_registered){
		irq_disable(bus->parent_irq);
		if((r=irq_unregister_handler(bus->parent_irq,pmic_arb_irq_handler,bus))!=0)return r;
		bus->parent_irq_registered=false;
	}
	if(bus->domain){
		if((r=irq_domain_dispose_mappings(bus->domain))!=0)return r;
		if((r=irq_domain_remove(bus->domain))!=0)return r;
		bus->domain=NULL;
	}
	if(bus->controller.registered){
		if((r=spmi_controller_unregister(&bus->controller))!=0)return r;
	}
	free(bus->ppid_to_apid);
	bus->ppid_to_apid=NULL;
	free(bus->apids);
	bus->apids=NULL;
	bus->cleanup_pending=false;
	return 0;
}

static int pmic_arb_bus_init(pmic_arb*arb,of_node*node,unsigned id){
	pmic_arb_bus*bus=&arb->buses[id];
	irq_type parent_type;
	int r;
	dev_debug(arb->dev,"SPMI bus %u: initialize resources",id);
	*bus=(pmic_arb_bus){
		.arb=arb,
		.node=*node,
		.id=(uint8_t)id,
	};
	spinlock_init(&bus->hw_lock);
	bus->intr=pmic_arb_map_resource(arb->dev,node,"intr",&bus->intr_size);
	bus->cnfg=pmic_arb_map_resource(arb->dev,node,"cnfg",&bus->cnfg_size);
	if(!bus->intr||!bus->cnfg)return ENODEV;
	dev_verb(arb->dev,"SPMI bus %u: intr %#"FMT_H64"/%zu cnfg %#"FMT_H64"/%zu",id,
		(uint64_t)(uintptr_t)bus->intr,bus->intr_size,
		(uint64_t)(uintptr_t)bus->cnfg,bus->cnfg_size);
	if(pmic_arb_is_v8(arb->revision)){
		bus->apid_owner=pmic_arb_map_resource(arb->dev,node,"chnl_owner",&bus->apid_owner_size);
		if(!bus->apid_owner)return ENODEV;
	}
	if((r=pmic_arb_init_mapping(bus))!=0)goto fail;
	dev_debug(arb->dev,"SPMI bus %u: APID range %u..%u",id,
		bus->base_apid,bus->base_apid+bus->apid_count-1U);
	bus->controller=(spmi_controller){
		.dev=arb->dev,
		.node=*node,
		.ops=&pmic_arb_controller_ops,
		.private=bus,
		.max_transfer=PMIC_ARB_MAX_TRANS_BYTES,
	};
	snprintf(bus->controller.name,sizeof(bus->controller.name),"%s-spmi%u",arb->dev->id,id);
	if((r=spmi_controller_register(&bus->controller))!=0)goto fail;
	dev_debug(arb->dev,"SPMI bus %u: controller registered",id);
	bus->chip=(irq_chip){
		.name="qcom-spmi-pmic-arb",
		.data=bus,
		.enable=pmic_arb_irq_enable,
		.disable=pmic_arb_irq_disable,
		.ack_irq=pmic_arb_irq_ack,
		.eoi=pmic_arb_irq_eoi,
		.set_type=pmic_arb_irq_set_type,
	};
	bus->domain=irq_domain_create(
		"qcom-spmi-pmic-arb",
		of_node_get_fdt(node),
		node->node,
		1ULL<<29,
		&bus->chip,
		&pmic_arb_domain_ops,
		bus,
		NULL,
		0
	);
	if(!bus->domain){
		r=errno?:ENOMEM;
		goto fail;
	}
	dev_debug(arb->dev,"SPMI bus %u: IRQ domain created",id);
	if((r=of_irq_get(node,0,&bus->parent_irq,&parent_type))!=0)goto fail;
	dev_debug(arb->dev,"SPMI bus %u: parent IRQ %u",id,bus->parent_irq);
	if((r=irq_register(bus->parent_irq,pmic_arb_irq_handler,bus,"qcom-spmi-pmic-arb"))!=0)goto fail;
	bus->parent_irq_registered=true;
	if(parent_type!=IRQ_TYPE_NONE&&(r=irq_set_type(bus->parent_irq,parent_type))!=0)goto fail;
	irq_enable(bus->parent_irq);
	return 0;
fail:
	if(pmic_arb_bus_cleanup(bus)!=0)bus->cleanup_pending=true;
	return r;
}

static int pmic_arb_get_core_resources(pmic_arb*arb){
	dev_debug(arb->dev,"SPMI arbiter: map core resources");
	arb->core=pmic_arb_map_resource(arb->dev,&arb->dev->of,"core",&arb->core_size);
	if(!arb->core||arb->core_size<8)return ENODEV;
	uint32_t version=arb_read(arb->core,PMIC_ARB_VERSION);
	for(device_mem*resource=arb->dev->res;resource;resource=resource->next)
		if((uint8_t*)(uintptr_t)resource->base==arb->core)arb->core_phys=resource->real;
	arb->version=version;
	arb->features=arb_read(arb->core,PMIC_ARB_FEATURES);
	pmic_arb_record_identity(arb);
	dev_verb(arb->dev,"SPMI arbiter: core %#"FMT_H64"/%zu version %#x",
		(uint64_t)(uintptr_t)arb->core,arb->core_size,version);
	arb->revision=pmic_arb_version_revision(version);
	dev_debug(arb->dev,"SPMI arbiter: selected revision %s",pmic_arb_revision_name(arb->revision));
	if(arb->revision==PMIC_ARB_V1){
		arb->rd_base=arb->core;
		arb->wr_base=arb->core;
		arb->rd_size=arb->core_size;
		arb->wr_size=arb->core_size;
		arb->max_periphs=PMIC_ARB_MAX_PERIPHS_V5;
		return 0;
	}
	arb->rd_base=pmic_arb_map_resource(arb->dev,&arb->dev->of,"obsrvr",&arb->rd_size);
	arb->wr_base=pmic_arb_map_resource(arb->dev,&arb->dev->of,"chnls",&arb->wr_size);
	if(!arb->rd_base||!arb->wr_base)return ENODEV;
	if(pmic_arb_is_v8(arb->revision)){
		arb->apid_map=pmic_arb_map_resource(arb->dev,&arb->dev->of,"chnl_map",&arb->apid_map_size);
		if(!arb->apid_map)return ENODEV;
		arb->max_periphs=PMIC_ARB_MAX_PERIPHS_V8;
	}else arb->max_periphs=arb->revision==PMIC_ARB_V7?PMIC_ARB_MAX_PERIPHS_V7:PMIC_ARB_MAX_PERIPHS_V5;
	return 0;
}

static int pmic_arb_probe(device*dev){
	pmic_arb*arb;
	fdt tree;
	uint32_t value;
	int node;
	int probe_error;
	int r;
	if(unlikely(!dev||(arb=dev->data)==NULL||(tree=of_node_get_fdt(&dev->of))==NULL))RET(EINVAL);
	dev_debug(dev,"SPMI arbiter probe enter");
	*arb=(pmic_arb){.dev=dev};
	if((r=pmic_arb_get_core_resources(arb))!=0)return r;
	dev_debug(dev,"SPMI arbiter: core resources ready");
	if(of_read_u32(&dev->of,"qcom,channel",&value)!=0||value>5U)RET(EINVAL);
	arb->channel=(uint8_t)value;
	if(of_read_u32(&dev->of,"qcom,ee",&value)!=0||value>5U)RET(EINVAL);
	arb->ee=(uint8_t)value;
	dev_debug(dev,"SPMI arbiter: EE %u channel %u",arb->ee,arb->channel);
	if (of_is_compatible(&dev->of, "qcom,spmi-pmic-arb")) {
		unsigned int bus_id = 0;

		/* Separate vendor arbiter nodes share registers but not APIDs. */
		r = of_read_u32(&dev->of, "qcom,bus-id", &value);
		if (!r)
			bus_id = value;
		else if (r != -FDT_ERR_NOTFOUND)
			RET(EINVAL);
		if (bus_id >= PMIC_ARB_MAX_BUSES)
			RET(EINVAL);
		r = pmic_arb_bus_init(arb, &dev->of, bus_id);
		if (r) {
			if (arb->buses[bus_id].cleanup_pending)
				arb->bus_count = bus_id + 1U;
			goto fail;
		}
		arb->bus_count = bus_id + 1U;
	} else {
		for(node=fdt_first_subnode(tree,dev->of.node);node>=0;node=fdt_next_subnode(tree,node)){
			const char*name;
			int length;
			of_node child;
			if(
				!fdt_is_enabled(tree,node)||(name=fdt_get_name(tree,node,&length))==NULL||length<4||
				strncmp(name,"spmi",4)!=0||(length>4&&name[4]!='@')
			)continue;
			if(arb->bus_count>=PMIC_ARB_MAX_BUSES){
				r=ENOSPC;
				goto fail;
			}
			child=(of_node){
				.fdt=dev->of.fdt,
				.node=node,
			};
			if((r=pmic_arb_bus_init(arb,&child,arb->bus_count))!=0){
				if(arb->buses[arb->bus_count].cleanup_pending)arb->bus_count++;
				goto fail;
			}
			arb->bus_count++;
		}
		if(!arb->bus_count)RET(ENODEV);
	}
	dev_info(dev,"Qualcomm SPMI PMIC arbiter %s with %u bus(es)",pmic_arb_revision_name(arb->revision),arb->bus_count);
	return 0;
fail:
	probe_error=r;
	while(arb->bus_count){
		if((r=pmic_arb_bus_cleanup(&arb->buses[arb->bus_count-1U]))!=0){
			dev->remove_pending=true;
			return pmic_arb_probe_rollback_error(probe_error,r);
		}
		arb->bus_count--;
	}
	return pmic_arb_probe_rollback_error(probe_error,0);
}

static int pmic_arb_remove(device*dev){
	pmic_arb*arb=dev?dev->data:NULL;
	int r;
	if(unlikely(!arb))return EINVAL;
	while(arb->bus_count){
		if((r=pmic_arb_bus_cleanup(&arb->buses[arb->bus_count-1U]))!=0)return r;
		arb->bus_count--;
	}
	arb->dev=NULL,arb->core=NULL,arb->rd_base=NULL,arb->wr_base=NULL;
	arb->apid_map=NULL;
	return 0;
}

#endif
static const of_match pmic_arb_of_match[]={
	{"qcom,spmi-pmic-arb",NULL},
	{"qcom,x1e80100-spmi-pmic-arb",NULL},
	{"qcom,glymur-spmi-pmic-arb",NULL},
	{"qcom,kaanapali-spmi-pmic-arb",NULL},
	{"qcom,canoe-spmi-pmic-arb",NULL},
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_spmi_acpi,pmic_arb_of_match,false);
#else
extern const struct driver_acpi_ops qcom_spmi_acpi;

static driver pmic_arb_driver={
	.acpi=&qcom_spmi_acpi,
	.id="qcom-spmi-pmic-arb",
	.name="Qualcomm SPMI PMIC arbiter",
	.type=DRIVER_INTC,
	.data_size=sizeof(pmic_arb),
	.probe=pmic_arb_probe,
	.remove=pmic_arb_remove,
	.of=(of_match*)pmic_arb_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(pmic_arb_driver);
#endif
