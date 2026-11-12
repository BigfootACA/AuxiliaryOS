/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"
#include<kernel/mm/mmio.h>
#include<string.h>
#if defined(__aarch64__)
#include<kernel/soc/cpu.h>
#include"../../soc/intc/gic-v3/gic-v3-internal.h"

/*
 * Like the GICC-based ACPI form, name each CPU's own frame: an OS walking a
 * GICR range cannot know a stride wider than the architectural frame.
 */
static int describe_redistributors(device*dev,acpi_description_builder*builder){
	for(unsigned i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		acpi_object_description object={.kind=ACPI_OBJECT_GIC_REDIST,.uid=i};
		acpi_object_token token;
		if(!cpus_virt_map[i]||!gic_v3_cpu_redistributor(dev->data,i,&object.gic_redist.base))continue;
		int error=acpi_description_add(builder,&object,&token);
		if(error)return error;
	}
	return 0;
}
#endif

static bool primary_controller(const device*dev){
	irq_domain*domain=irq_get_primary_domain();
	return domain&&domain->fdt==of_node_get_fdt((of_node*)&dev->of)&&domain->node==dev->of.node;
}

static int describe_gic(device*dev,acpi_description_builder*builder,acpi_gic_version version){
	if(!primary_controller(dev))return 0;
	acpi_object_description object={.kind=ACPI_OBJECT_GIC};
	object.gic.version=version;
	spinlock_lock(&dev->lock);
	device_mem*dist=dev->res,*second=dist?dist->next:NULL;
	if(dist&&second){
		object.gic.distributor=dist->real;
		object.gic.distributor_size=dist->length;
		if(version==ACPI_GIC_V2){
			object.gic.cpu_interface=second->real;
			object.gic.cpu_interface_size=second->length;
		}else{
			object.gic.redistributor=second->real;
			object.gic.redistributor_size=second->length;
		}
	}
	spinlock_unlock(&dev->lock);
	if(!dist||!second)return ENODEV;
	irq_type type;
	int error=acpi_driver_gsi(&dev->of,0,&object.gic.maintenance_gsi,&type);
	if(error==ENOENT)object.gic.maintenance_gsi=0;
	else if(error)return error;
	else if(object.gic.maintenance_gsi<16||object.gic.maintenance_gsi>=32)return EINVAL;
	object.gic.maintenance_edge=type==IRQ_TYPE_EDGE_RISING||type==IRQ_TYPE_EDGE_FALLING;
	acpi_object_token token;
	return acpi_description_add(builder,&object,&token);
}

static int describe_v2(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	(void)context;
	return describe_gic(dev,builder,ACPI_GIC_V2);
}

#if defined(__aarch64__)
/* The SoC's MBI where a vendor tree leaves it out, its kernel using the ITS instead. */
static const struct{const char*soc;uint64_t alias;uint16_t first,count;}soc_mbi[]={
	{"qcom,sm8750",0x16010000,832,128},
	{"qcom,sun",0x16010000,832,128},
};

/*
 * MBI turns SPI writes to a GICD alias into MSIs; an MSI frame with SPI
 * override describes exactly that, so an OS without MBI support can use it.
 */
static int describe_mbi(device*dev,acpi_description_builder*builder){
	int length,alias_length;
	fdt tree=of_node_get_fdt(&dev->of);
	const fdt32_t*ranges=tree?fdt_getprop(tree,dev->of.node,"mbi-ranges",&length):NULL;
	const fdt32_t*alias=tree?fdt_getprop(tree,dev->of.node,"mbi-alias",&alias_length):NULL;
	acpi_object_description object={.kind=ACPI_OBJECT_GIC_MSI,.uid=0};
	object.gic_msi.size=0x1000;
	if(!ranges&&!alias&&tree){
		for(unsigned i=0;i<ARRAY_SIZE(soc_mbi);i++){
			if(fdt_node_check_compatible(tree,0,soc_mbi[i].soc))continue;
			object.gic_msi.base=soc_mbi[i].alias;
			object.gic_msi.first=soc_mbi[i].first;
			object.gic_msi.count=soc_mbi[i].count;
			acpi_object_token token;
			return acpi_description_add(builder,&object,&token);
		}
	}
	if(!ranges||length<(int)(2*sizeof(*ranges))||!alias)return 0;
	if(alias_length==sizeof(fdt64_t)){
		fdt64_t value;
		memcpy(&value,alias,sizeof(value));
		object.gic_msi.base=fdt64_to_cpu(value);
	}else if(alias_length==sizeof(fdt32_t))object.gic_msi.base=fdt32_to_cpu(*alias);
	else return ENOTSUP;
	object.gic_msi.first=(uint16_t)fdt32_to_cpu(ranges[0]);
	object.gic_msi.count=(uint16_t)fdt32_to_cpu(ranges[1]);
	acpi_object_token token;
	return acpi_description_add(builder,&object,&token);
}

static int describe_v3(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	(void)context;
	int error=describe_gic(dev,builder,ACPI_GIC_V3);
	if(!error&&primary_controller(dev))error=describe_redistributors(dev,builder);
	if(!error&&primary_controller(dev))error=describe_mbi(dev,builder);
	return error;
}
#endif

static int describe_v2m(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	(void)context;
	irq_domain*domain=irq_domain_find(of_node_get_fdt(&dev->of),dev->of.node);
	if(!domain||domain->parent!=irq_get_primary_domain())return 0;
	acpi_object_description object={.kind=ACPI_OBJECT_GIC_MSI};
	uint64_t mapped=0;
	spinlock_lock(&dev->lock);
	if(dev->res){
		object.gic_msi.base=dev->res->real;
		object.gic_msi.size=dev->res->length;
		mapped=dev->res->base;
	}
	spinlock_unlock(&dev->lock);
	if(!mapped||object.gic_msi.size<12)return ENODEV;
	uint32_t typer=mmio_read32((uint8_t*)(uintn_t)mapped+8);
	object.gic_msi.first=(typer>>16)&0x3ff;
	object.gic_msi.count=typer&0x3ff;
	object.uid=object.gic_msi.first;
	acpi_object_token token;
	return acpi_description_add(builder,&object,&token);
}

static const driver_acpi_ops v2_ops={.describe=describe_v2};
#if defined(__aarch64__)
static const driver_acpi_ops v3_ops={.describe=describe_v3};
#endif
static const driver_acpi_ops msi_ops={.describe=describe_v2m};
REGISTER_DRIVER_ACPI(gic_v2_description,"arm-gic-v2",&v2_ops);
#if defined(__aarch64__)
REGISTER_DRIVER_ACPI(gic_v3_description,"arm-gic-v3",&v3_ops);
#endif
REGISTER_DRIVER_ACPI(gic_v2m_description,"gic-v2m",&msi_ops);
