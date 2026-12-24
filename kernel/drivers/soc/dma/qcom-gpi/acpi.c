/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* QUP GPI DMA engines (QGPI). */

#include<kernel/soc/qcom/acpi.h>
#include<stdio.h>

#define GPI_HID "QCOMF185"
#define GPI_GSI_OFFSET 0x4000U
#define GPI_GSI_SIZE 0x50000U
#define GPI_MAX_INTERFACES 12

/* Parts whose QUP blocks 1 and 2 sit at the addresses gpi_block_number() knows. */
static const struct{
	const char*soc;
	const char*compatible;
}gpi_parts[]={
	{"sm8750","qcom,sm8750-gpi-dma"},
	{"eliza","qcom,eliza-gpi-dma"},
};

static const char*gpi_part_compatible(const void*fdt){
	for(size_t i=0;i<ARRAY_SIZE(gpi_parts);i++)
		if(acpi_dt_compatible_contains(fdt,0,gpi_parts[i].soc))return gpi_parts[i].compatible;
	return NULL;
}

bool gpi_numbers_engines(const void*fdt){
	return gpi_part_compatible(fdt)!=NULL;
}

/* The QGPI _UID names a hardware QUP block, not an index of enabled nodes. */
bool gpi_block_number(const void*fdt,int node,size_t*block){
	uint64_t base;
	const char*compatible=gpi_part_compatible(fdt);
	if(!compatible||!acpi_dt_is_compatible(fdt,node,compatible)||acpi_dt_get_reg(fdt,node,0,&base,NULL))return false;
	switch(base){
		case 0x00a00000:*block=1;return true;
		case 0x00800000:*block=2;return true;
		default:
			acpi_dt_warn("unknown GPI block at 0x%llx",(unsigned long long)base);
			return false;
	}
}

/*
 * The QUP block and serial engine a dmas entry names. Upstream specifiers
 * hold channel, engine and protocol; downstream appends a TRE count and
 * flags, the engine still second.
 */
bool gpi_dma_engine(const void*fdt,const uint32_t*dmas,int length,size_t*block,uint32_t*engine){
	uint64_t cells;
	int provider;
	if(!dmas||length<(int)(4*sizeof(uint32_t)))return false;
	provider=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(dmas[0]));
	if(provider<0||acpi_dt_get_integer(fdt,provider,"#dma-cells",&cells)||cells<3||length<(int)((cells+1)*sizeof(uint32_t)))return false;
	if(!gpi_block_number(fdt,provider,block)||!*block)return false;
	*engine=fdt32_to_cpu(dmas[2]);
	return true;
}

/* Upstream names, else the downstream binding's. */
static int gpi_get_integer(const void*fdt,int node,const char*name,const char*downstream,uint64_t*value){
	return acpi_dt_get_integer(fdt,node,name,value)&&acpi_dt_get_integer(fdt,node,downstream,value)?ENOENT:0;
}

static void gpi_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device,resources;
	uint64_t base,size,channels,mask;
	size_t block;
	char name[5];
	const void*fdt=context->fdt;
	if(!gpi_block_number(fdt,node,&block)||acpi_dt_get_reg(fdt,node,0,&base,&size))return;
	if(
		gpi_get_integer(fdt,node,"dma-channels","qcom,max-num-gpii",&channels)||
		gpi_get_integer(fdt,node,"dma-channel-mask","qcom,gpii-mask",&mask)||
		!channels||channels>GPI_MAX_INTERFACES||!mask||mask>=(1ULL<<channels)||
		acpi_dt_interrupt_count(fdt,node)!=channels||size<GPI_GSI_OFFSET+GPI_GSI_SIZE
	){
		acpi_dt_warn("incomplete GPI resources for %s",fdt_get_name(fdt,node,NULL));
		return;
	}
	if(!dsdt_device_name(name,"QGP","GP",block))return;
	aml_bytes_init(&resources);
	/* Linux maps the QUP window; the QGPI contract starts at its GSI block. */
	aml_gen_rd_memory32_fixed(&resources,true,(uint32_t)base+GPI_GSI_OFFSET,GPI_GSI_SIZE);
	for(size_t slot=0;slot<channels;slot++){
		uint32_t gsi,flags;
		if(!(mask&(1ULL<<slot)))continue;
		if(acpi_dt_get_interrupt(fdt,node,slot,&gsi,&flags)){
			aml_bytes_free(&resources);
			return;
		}
		aml_gen_rd_interrupt(
			&resources,AML_RD_INT_CONSUMER|
			(flags&(ACPI_DT_IRQ_EDGE_RISING|ACPI_DT_IRQ_EDGE_FALLING)?AML_RD_INT_EDGE:0)|
			(flags&(ACPI_DT_IRQ_EDGE_FALLING|ACPI_DT_IRQ_LEVEL_LOW)?AML_RD_INT_ACTIVE_LOW:0),&gsi,1
		);
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(fdt,GPI_HID).text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",block);
	aml_gen_name_integer(&device,"_STA",0x0f);
	dsdt_add_coherency(&device,fdt,node);
	dsdt_add_dependency(&device,"\\_SB.PEP0");
	/* Only APPS-owned GPIIs; GPCC/GPMK keep their hardware IDs. */
	aml_gen_name_integer(&device,"GPCC",channels);
	aml_gen_name_integer(&device,"GPMK",mask);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,fdt,node);
	dsdt_add_tree_path(&device,fdt,node);
	aml_gen_device(scope,name,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,name);
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}


static bool gpi_bus_name(aml_bytes*device,const void*fdt,int node){
	int length;
	const uint32_t*dmas=fdt_getprop(fdt,node,"dmas",&length);
	size_t block;
	uint32_t engine;
	if(!gpi_dma_engine(fdt,dmas,length,&block,&engine))return false;
	char text[24];
	snprintf(text,sizeof(text),"QUP_%u_SE_%u",(unsigned)block,engine);
	aml_gen_name_unicode(device,"_STR",text);
	return true;
}

const driver_acpi_ops qcom_gpi_acpi={
	.dt_order=ACPI_DT_GPI,
	.dt_bus_name=gpi_bus_name,
	.dt_describe=gpi_add,
};
