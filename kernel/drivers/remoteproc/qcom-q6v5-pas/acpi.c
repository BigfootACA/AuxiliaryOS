/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Audio and compute DSPs (ADSP, CDSP), their loader, cooling device and audio children. */

#include<kernel/firmware/acpi-dt.h>
#include<kernel/core/of.h>
#include<stdio.h>

#define ADSP_DEVICE_NAME "ADSP"
#define ADSP_HID "QCOMF10E"
#define CDSP_DEVICE_NAME "CDSP"
#define CDSP_HID "QCOMF113"
#define ADSP_STA_PRESENT 0x0f
#define ADSP_WDOG_NAME "wdog"

#define PILC_DEVICE_NAME "PILC"
#define PILC_HID "QCOMF10C"

#define TMD_BASE_NAME "SBTD"
#define TMD_BASE_PATH "\\_SB.SBTD"
#define TMD_BASE_HID "QCOMF11D"
#define TMD_CID "QCOMFFE0"
#define TMD_CDSP_NAME "CSW0"
#define TMD_CDSP_PATH "\\_SB.CSW0"
#define TMD_CDSP_HID "QCOMF11C"
#define CDSP_PATH "\\_SB.CDSP"
#define ADSP_PATH "\\_SB.ADSP"

#define ADCM_DEVICE_NAME "ADCM"
#define ADCM_ADDRESS 1
#define ADCM_APM_COMPATIBLE "qcom,q6apm-dais"
#define ADCM_ION_COMPATIBLE "qcom,msm-audio-ion"
#define ADSP_CHILD_METHOD "CHLD"

#define AUCD_DEVICE_NAME "AUCD"
#define AUCD_PATH "\\_SB.ADSP.ADCM.AUCD"
#define AUCD_HID "QCOMF182"
#define AUCD_ADDRESS 0
#define AUCD_CODEC_COMPATIBLE "qcom,wcd9385-codec"
#define AUCD_RESET_NAME "reset-gpios"
#define AUCD_WAKEUP_NAME "wakeup"
#define AUCD_CORE_NAME "core"
#define AUCD_DMIC_COMPATIBLE "qcom,sm8550-lpass-va-macro"
#define AUCD_DMIC_RATE_NAME "qcom,dmic-sample-rate"

#define QCRT_DEVICE_NAME "QCRT"
#define QCRT_HID "QCOMF183"
#define QCRT_ADDRESS 0

#define ACXS_DEVICE_NAME "ACXS"
#define ACXS_HID "QCOMF184"

#define ADCM_MAX_CHILDREN 2

static const char*const adsp_dependencies[]={
	"\\_SB.PEP0","\\_SB.PILC","\\_SB.GLNK","\\_SB.IPC0","\\_SB.RPEN","\\_SB.SSDD","\\_SB.SOCP",
};

static const struct{
	const char*name;
	const char*downstream_name;
	const char*key;
}pil_regions[]={
	{"adspslpi","adspslpi_region","pil-ADSP"},
	{"q6-adsp-dtb","q6_adsp_dtb_region","pil-ADSP_DTB"},
	{"cdsp","cdsp_region","pil-CDSP"},
	{"q6-cdsp-dtb","q6_cdsp_dtb_region","pil-CDSP_DTB"},
	{"gpu-micro-code","gpu_microcode_region","pil-GFXSUC"},
	{"spss","spss_region_region","pil-SPSS"},
	{"video","video_region","pil-VENUS"},
	{"global-sync","global_sync_region","pil-region-SHR0"},
};

/* PILC and SBTD are shared by both DSPs and published once per run. */
static bool adsp_pilc_added;
static bool adsp_tmd_base_added;

static bool adsp_add_interrupt(aml_bytes*resources,const void*fdt,int node,const char*name,bool edge){
	int index=0;
	uint32_t gsi,dt_flags=0;
	uint8_t flags=AML_RD_INT_CONSUMER;
	if(name)index=fdt_stringlist_search(fdt,node,"interrupt-names",name);
	if(index<0||acpi_dt_get_interrupt(fdt,node,(size_t)index,&gsi,&dt_flags)){
		acpi_dt_error("%s has no %s interrupt",fdt_get_name(fdt,node,NULL),name?name:"first");
		return false;
	}
	if(edge||(dt_flags&(ACPI_DT_IRQ_EDGE_RISING|ACPI_DT_IRQ_EDGE_FALLING)))flags|=AML_RD_INT_EDGE;
	if(dt_flags&(ACPI_DT_IRQ_EDGE_FALLING|ACPI_DT_IRQ_LEVEL_LOW))flags|=AML_RD_INT_ACTIVE_LOW;
	aml_gen_rd_interrupt(resources,flags,&gsi,1);
	acpi_dt_info("%s %s is GSIV %u flags 0x%x",fdt_get_name(fdt,node,NULL),name?name:"first",gsi,dt_flags);
	return true;
}

static void adsp_add_pilc(aml_bytes*scope,const void*fdt){
	aml_bytes device,properties;
	size_t count=0;
	if(adsp_pilc_added)return;
	adsp_pilc_added=true;
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(fdt,PILC_HID).text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",ADSP_STA_PRESENT);
	aml_bytes_init(&properties);
	for(size_t i=0;i<ARRAY_SIZE(pil_regions);i++){
		const char*key=pil_regions[i].key;
		if(dsdt_add_reserved_region_property(&properties,fdt,key,pil_regions[i].name,NULL)||
			dsdt_add_reserved_region_property(&properties,fdt,key,pil_regions[i].downstream_name,NULL))count++;
	}
	dsdt_add_properties(&device,&properties,count);
	aml_bytes_free(&properties);
	aml_gen_device(scope,PILC_DEVICE_NAME,&device);
	aml_bytes_free(&device);
	acpi_dt_info("%s is %s",PILC_DEVICE_NAME,dsdt_soc_hid(fdt,PILC_HID).text);
}

static void remoteproc_add(aml_bytes*scope,acpi_dt_context*context,int node,const char*name,const char*hid){
	aml_bytes device,resources;
	adsp_add_pilc(scope,context->fdt);
	aml_bytes_init(&resources);
	adsp_add_interrupt(&resources,context->fdt,node,ADSP_WDOG_NAME,false);
	dsdt_add_registers(&resources,context->fdt,node);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",hid);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	dsdt_add_coherency(&device,context->fdt,node);
	aml_gen_name_integer(&device,"_STA",ADSP_STA_PRESENT);
	dsdt_add_dependencies(&device,adsp_dependencies,ARRAY_SIZE(adsp_dependencies));
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,context->fdt,node);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,name,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,name);
	acpi_dt_info("%s is %s (%s)",name,hid,fdt_get_name(context->fdt,node,NULL));
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static void tmd_add_base(aml_bytes*scope,const void*fdt){
	aml_bytes device;
	if(adsp_tmd_base_added)return;
	adsp_tmd_base_added=true;
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(fdt,TMD_BASE_HID).text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",ADSP_STA_PRESENT);
	aml_gen_device(scope,TMD_BASE_NAME,&device);
	aml_bytes_free(&device);
	acpi_dt_info("%s is %s",TMD_BASE_NAME,dsdt_soc_hid(fdt,TMD_BASE_HID).text);
}

static void tmd_add(aml_bytes*scope,acpi_dt_context*context,const char*name,const char*path,const char*hid,const char*subsystem){
	aml_bytes device;
	const char*dependencies[2];
	tmd_add_base(scope,context->fdt);
	dependencies[0]=subsystem;
	dependencies[1]=TMD_BASE_PATH;
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",hid);
	aml_gen_name_string8(&device,"_CID",TMD_CID);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",ADSP_STA_PRESENT);
	dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
	aml_gen_device(scope,name,&device);
	aml_bytes_free(&device);
	if(context->cooling.count<ACPI_COOLING_MAX)context->cooling.paths[context->cooling.count++]=path;
	acpi_dt_info("%s is %s on %s",name,hid,subsystem);
}

static size_t adsp_count,cdsp_count;

static void adsp_begin(aml_bytes*scope,acpi_dt_context*context){
	adsp_pilc_added=false;
	adsp_tmd_base_added=false;
	adsp_count=cdsp_count=0;
}

static void adsp_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	if(index)return;
	remoteproc_add(scope,context,node,ADSP_DEVICE_NAME,dsdt_soc_hid(context->fdt,ADSP_HID).text);
}

/* The SoundWire controller a codec's link property points into. */
static int aucd_link_controller(const void*fdt,int codec,const char*property){
	const fdt32_t*cell;
	int length,device;
	cell=fdt_getprop(fdt,codec,property,&length);
	if(!cell||length<(int)sizeof(*cell))return -1;
	device=of_node_offset_by_phandle(fdt,fdt32_to_cpu(*cell));
	if(device<0)return -1;
	device=acpi_dt_parent(fdt,device);
	if(device<0||!acpi_dt_is_enabled(fdt,device))return -1;
	return device;
}

/* The hardware IDs @bus gives its children: the bus name, then the child's own ID. */
static void adsp_add_children(aml_bytes*parent,const void*fdt,const char*bus,const char*const*hids,size_t count){
	aml_bytes elements,value,body;
	char hwid[16];
	aml_bytes_init(&elements);
	for(size_t i=0;i<count;i++){
		snprintf(hwid,sizeof(hwid),"%s\\%s",bus,dsdt_soc_hid(fdt,hids[i]).text);
		aml_gen_string(&elements,hwid);
	}
	aml_bytes_init(&value);
	aml_gen_package(&value,count,&elements);
	aml_bytes_init(&body);
	aml_gen_return(&body,&value);
	aml_gen_method(parent,ADSP_CHILD_METHOD,0,false,&body);
	aml_bytes_free(&body);
	aml_bytes_free(&value);
	aml_bytes_free(&elements);
}

static bool aucd_wcd_resources(aml_bytes*resources,acpi_dt_context*context,int codec){
	aml_bytes property;
	int rx,tx;
	bool complete;
	rx=aucd_link_controller(context->fdt,codec,"qcom,rx-device");
	tx=aucd_link_controller(context->fdt,codec,"qcom,tx-device");
	if(rx<0||tx<0){
		acpi_dt_warn("%s has no enabled RX and TX SoundWire links",fdt_get_name(context->fdt,codec,NULL));
		return false;
	}
	aml_bytes_init(&property);
	complete=dsdt_add_gpio_property(resources,&property,context,codec,AUCD_RESET_NAME,AUCD_PATH,0)&&
		adsp_add_interrupt(resources,context->fdt,tx,AUCD_WAKEUP_NAME,true)&&
		adsp_add_interrupt(resources,context->fdt,tx,AUCD_CORE_NAME,true)&&
		adsp_add_interrupt(resources,context->fdt,rx,NULL,true);
	aml_bytes_free(&property);
	return complete;
}

static int aucd_dmic_macro(const void*fdt){
	int macro=acpi_dt_find_compatible(fdt,AUCD_DMIC_COMPATIBLE);
	if(macro<0||!acpi_dt_is_enabled(fdt,macro))return -1;
	if(!acpi_dt_getprop(fdt,macro,AUCD_DMIC_RATE_NAME,NULL))return -1;
	return macro;
}

/* The codec: a WCD on SoundWire, or else digital microphones on the VA macro. */
static bool aucd_add(aml_bytes*adcm,acpi_dt_context*context){
	aml_bytes device,resources,miniport;
	int codec=acpi_dt_find_compatible(context->fdt,AUCD_CODEC_COMPATIBLE);
	aml_bytes_init(&resources);
	if(codec>=0&&acpi_dt_is_enabled(context->fdt,codec)){
		if(!aucd_wcd_resources(&resources,context,codec)){
			acpi_dt_warn("%s cannot be described; not published",AUCD_DEVICE_NAME);
			aml_bytes_free(&resources);
			return false;
		}
	}else{
		codec=aucd_dmic_macro(context->fdt);
		if(codec<0){
			aml_bytes_free(&resources);
			return false;
		}
	}
	aml_bytes_init(&device);
	aml_gen_name_integer(&device,"_ADR",AUCD_ADDRESS);
	aml_gen_name_integer(&device,"_STA",ADSP_STA_PRESENT);
	if(resources.size)aml_gen_current_resources(&device,&resources);
	aml_bytes_init(&miniport);
	aml_gen_name_integer(&miniport,"_ADR",QCRT_ADDRESS);
	aml_gen_name_integer(&miniport,"_STA",ADSP_STA_PRESENT);
	aml_gen_device(&device,QCRT_DEVICE_NAME,&miniport);
	aml_bytes_free(&miniport);
	adsp_add_children(&device,context->fdt,AUCD_DEVICE_NAME,&(const char*){QCRT_HID},1);
	aml_gen_device(adcm,AUCD_DEVICE_NAME,&device);
	acpi_dt_info("%s for %s",AUCD_PATH,fdt_get_name(context->fdt,codec,NULL));
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
	return true;
}

static void adsp_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_bytes device,children,streaming;
	const char*dependencies[1];
	const char*hids[ADCM_MAX_CHILDREN];
	const fdt32_t*cell;
	int node,smmu,length;
	size_t count;
	if(!claimed)return;
	node=acpi_dt_find_compatible(context->fdt,ADCM_APM_COMPATIBLE);
	/* The vendor audio stack gives the same stream context banks to its ION heap. */
	if(node<0||!acpi_dt_is_enabled(context->fdt,node))node=acpi_dt_find_compatible(context->fdt,ADCM_ION_COMPATIBLE);
	if(node<0||!acpi_dt_is_enabled(context->fdt,node)){
		acpi_dt_warn("no %s; %s not published",ADCM_APM_COMPATIBLE,ADCM_DEVICE_NAME);
		return;
	}
	cell=fdt_getprop(context->fdt,node,"iommus",&length);
	smmu=cell&&length>=(int)sizeof(*cell)?of_node_offset_by_phandle(context->fdt,fdt32_to_cpu(*cell)):-1;
	dependencies[0]=smmu>=0?acpi_namespace_lookup(&context->namespace,smmu):NULL;
	if(!dependencies[0]){
		acpi_dt_warn("the audio stream SMMU is not published; %s not published",ADCM_DEVICE_NAME);
		return;
	}
	aml_bytes_init(&device);
	aml_gen_name_integer(&device,"_ADR",ADCM_ADDRESS);
	aml_gen_name_integer(&device,"_STA",ADSP_STA_PRESENT);
	dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
	count=0;
	if(aucd_add(&device,context))hids[count++]=AUCD_HID;
	aml_bytes_init(&streaming);
	aml_gen_name_integer(&streaming,"_ADR",count);
	aml_gen_name_integer(&streaming,"_STA",ADSP_STA_PRESENT);
	aml_gen_device(&device,ACXS_DEVICE_NAME,&streaming);
	aml_bytes_free(&streaming);
	hids[count++]=ACXS_HID;
	adsp_add_children(&device,context->fdt,ADCM_DEVICE_NAME,hids,count);
	aml_bytes_init(&children);
	aml_gen_device(&children,ADCM_DEVICE_NAME,&device);
	aml_gen_scope(scope,ADSP_PATH,&children);
	acpi_dt_info("%s.%s on %s",ADSP_PATH,ADCM_DEVICE_NAME,dependencies[0]);
	aml_bytes_free(&children);
	aml_bytes_free(&device);
}

static void cdsp_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	if(index)return;
	remoteproc_add(scope,context,node,CDSP_DEVICE_NAME,dsdt_soc_hid(context->fdt,CDSP_HID).text);
	tmd_add(scope,context,TMD_CDSP_NAME,TMD_CDSP_PATH,dsdt_soc_hid(context->fdt,TMD_CDSP_HID).text,CDSP_PATH);
}

static void pas_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	if(acpi_dt_compatible_contains(context->fdt,node,"adsp-pas"))adsp_add(scope,context,node,adsp_count++);
	else if(acpi_dt_compatible_contains(context->fdt,node,"cdsp-pas"))cdsp_add(scope,context,node,cdsp_count++);
}

const driver_acpi_ops qcom_pas_acpi={
	.dt_order=ACPI_DT_ADSP,
	.dt_begin=adsp_begin,
	.dt_describe=pas_add,
	.dt_end=adsp_end,
};
