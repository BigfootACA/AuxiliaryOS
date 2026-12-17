/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* PMIC glink (PMGK), battery manager (PMBM), and charger-managed fuel gauges with UCSI. */

#include<kernel/soc/qcom/acpi.h>
#include<stdio.h>

#define PMGK_DEVICE_NAME "PMGK"
#define PMGK_HID "QCOMF189"
#define PMGK_STA 0x0b
#define PMGK_LINK_NAME "LKUP"
#define PMGK_LINK_PATH "\\_SB.PMGK.LKUP"
#define PMGK_PORT_METHOD "GEPT"
#define PMGK_LINK_METHOD "LKST"
#define PMBM_DEVICE_NAME "PMBM"
#define PMBM_HID "QCOMF18A"
#define PMBM_PATH "\\_SB.PMBM"
#define PMBM_LOADED_NAME "BMLD"
#define PMBM_LOADED_PATH "\\_SB.BMLD"
#define PMBM_DEPENDENCY "\\_SB.PMGK"
#define PMBM_STA_PRESENT 0x0f
#define PMBM_STA_ABSENT 0x00
#define ACPI_DEVICE_CHECK 0x01
#define AML_NULL_NAME 0x00

/* A charger-managed variant: the gauges and charge pump sit on the I2C buses. */
#define MCA_COMPATIBLE "xiaomi,mca-pmic-glink"
#define MCA_GAUGE_COMPATIBLE "ti,bq27z561"
/*
 * Windows' PMIC GLINK driver drives the last I2C device in PMGK _CRS as an
 * SC8541 charge pump, whatever it is. Only a pump it supports goes there;
 * with any other pump, or none, PMGK carries no pump I2C and asks for
 * buck-only charging through this _DSD property instead.
 */
#define MCA_MODE_PROPERTY "qcom,mca-mode"
#define MCA_MODE_BUCK_ONLY "buck-only"
static const char*const mca_supported_pumps[]={"southchip,sc8541"};
static const char*const mca_other_pumps[]={"sc8585_master","southchip,sc8585"};
#define MCA_MAX_GAUGES 2
#define MCA_DEFAULT_SPEED 100000
#define PMGK_MAX_DEPS 8
#define UCSI_GLINK_COMPATIBLE "qcom,ucsi-glink"
#define ALTMODE_GLINK_COMPATIBLE "qcom,altmode-glink"
#define ALTMODE_DEVICE_NAME "UCS0"
#define ALTMODE_PATH "\\_SB.UCS0"
#define ALTMODE_HID "CLFN000C"
#define ALTMODE_BUFFER "PANB"
#define ALTMODE_BUFFER_PATH "\\_SB.UCS0.PANB"
#define ALTMODE_BUFFER_SIZE 16
#define ALTMODE_NOTIFY_METHOD "UPAN"
#define ALTMODE_READ_METHOD "GPAN"
#define ALTMODE_ACK_METHOD "PACK"
#define ALTMODE_CHANGED 0x80
#define GAUGE_HID "CLFN0007"
#define GAUGE_DEVICE_PREFIX "BAT"
#define GAUGE_STA 0x1f

#define UCSI_DEVICE_NAME "UCSI"
#define UCSI_PATH "\\_SB.UCSI"
#define UCSI_LOADED_NAME "UCLD"
#define UCSI_LOADED_PATH "\\_SB.UCLD"
#define UCSI_HID "USBC000"
#define UCSI_CID "PNP0CA0"
#define UCSI_CONNECTOR_NAME "UCN0"
#define UCSI_DSM_UUID "6f8398c2-7ca4-11e4-ad36-631042b5008f"
#define UCSI_DEPENDENCY "\\_SB.PMGK"
#define UCSI_MAILBOX_REGION "USBC"
#define UCSI_MAILBOX_SIZE 0x30
#define UCSI_TRANSFER_SIZE 0x32
#define UCSI_ABD_PORT 0x03
#define UCSI_ABD_REGION "\\_SB.ABD.ROP1"
#define UCSI_ABD_CONTROLLER "\\_SB.ABD"
#define UCSI_ABD_FIELD "UCSI"
#define UCSI_ABD_PATH "\\_SB.PMGK.UCSI"
#define UCSI_PMGK_BUFFER "UBUF"
#define UCSI_DEVICE_BUFFER "BUFF"
#define UCSI_NOTIFY_METHOD "USBN"
#define UCSI_WRITE_METHOD "OPMW"
#define UCSI_READ_METHOD "OPMR"

static const struct{
	const char*name;
	uint32_t bit;
	uint32_t bits;
}ucsi_buffer_fields[]={
	{"BSTA",0,8},
	{"BSIZ",8,8},
	{"BVER",16,16},
	{"BCCI",48,32},
	{"BCTL",80,64},
	{"BMGI",144,128},
	{"BMGO",272,128},
};

static const aml_field_unit ucsi_mailbox[]={
	{"VERS",16},
	{"RESV",16},
	{"CCI_",32},
	{"CTRL",64},
	{"MSGI",128},
	{"MSGO",128},
};

static const uint8_t ucsi_dsm_functions[]={0x0f};

/* Present once the link is up or the device was seen before. */
static void pmic_glink_add_link_gated_status(aml_bytes*device,const char*loaded_path){
	aml_bytes body,then,link,loaded,null,either,one,predicate,present,absent;
	aml_bytes_init(&body);
	aml_bytes_init(&then);
	aml_bytes_init(&link);
	aml_bytes_init(&loaded);
	aml_bytes_init(&null);
	aml_bytes_init(&either);
	aml_bytes_init(&one);
	aml_bytes_init(&predicate);
	aml_bytes_init(&present);
	aml_bytes_init(&absent);
	aml_gen_name_ref(&link,PMGK_LINK_PATH);
	aml_gen_name_ref(&loaded,loaded_path);
	aml_bytes_append_byte(&null,AML_NULL_NAME);
	aml_gen_integer(&one,1);
	aml_gen_integer(&present,PMBM_STA_PRESENT);
	aml_gen_integer(&absent,PMBM_STA_ABSENT);
	aml_gen_or(&either,&link,&loaded,&null);
	aml_gen_equal(&predicate,&either,&one);
	aml_gen_store(&then,&one,&loaded);
	aml_gen_return(&then,&present);
	aml_gen_if_else(&body,&predicate,&then,NULL);
	aml_gen_return(&body,&absent);
	aml_gen_method(device,"_STA",0,false,&body);
	aml_bytes_free(&absent);
	aml_bytes_free(&present);
	aml_bytes_free(&predicate);
	aml_bytes_free(&one);
	aml_bytes_free(&either);
	aml_bytes_free(&null);
	aml_bytes_free(&loaded);
	aml_bytes_free(&link);
	aml_bytes_free(&then);
	aml_bytes_free(&body);
}

static void ucsi_store_name(aml_bytes*body,const char*source,const char*target){
	aml_bytes from,to;
	aml_bytes_init(&from);
	aml_gen_name_ref(&from,source);
	aml_bytes_init(&to);
	aml_gen_name_ref(&to,target);
	aml_gen_store(body,&from,&to);
	aml_bytes_free(&to);
	aml_bytes_free(&from);
}

static void ucsi_add_transfer_buffer(aml_bytes*device,const char*name){
	aml_bytes value,source;
	aml_bytes_init(&value);
	aml_gen_sized_buffer(&value,UCSI_TRANSFER_SIZE);
	aml_gen_name_bytes(device,name,&value);
	aml_bytes_free(&value);
	for(size_t i=0;i<ARRAY_SIZE(ucsi_buffer_fields);i++){
		aml_bytes_init(&source);
		aml_gen_name_ref(&source,name);
		aml_gen_create_field(device,&source,ucsi_buffer_fields[i].bit,ucsi_buffer_fields[i].bits,ucsi_buffer_fields[i].name);
		aml_bytes_free(&source);
	}
}

/* The PMGK side of UCSI: the charger's mailbox over the ABD I2C region. */
static void ucsi_add_pmic_glink_part(aml_bytes*device){
	aml_bytes connection,body,object,value;
	aml_bytes_init(&connection);
	aml_gen_rd_i2c(&connection,UCSI_ABD_PORT,0,UCSI_ABD_CONTROLLER);
	aml_gen_connection_field(
		device,UCSI_ABD_REGION,AML_FIELD_ACCESS_BUFFER,&connection,
		AML_FIELD_ACCESS_BUFFER,AML_FIELD_ATTRIB_RAW_BYTES,UCSI_MAILBOX_SIZE,
		UCSI_ABD_FIELD,UCSI_MAILBOX_SIZE*8
	);
	aml_bytes_free(&connection);
	ucsi_add_transfer_buffer(device,UCSI_PMGK_BUFFER);
	aml_bytes_init(&body);
	ucsi_store_name(&body,UCSI_ABD_FIELD,UCSI_PMGK_BUFFER);
	ucsi_store_name(&body,"BVER",UCSI_PATH ".VERS");
	ucsi_store_name(&body,"BMGI",UCSI_PATH ".MSGI");
	ucsi_store_name(&body,"BCCI",UCSI_PATH ".CCI_");
	aml_bytes_init(&object);
	aml_gen_name_ref(&object,UCSI_PATH);
	aml_bytes_init(&value);
	aml_gen_arg(&value,0);
	aml_gen_notify(&body,&object,&value);
	aml_bytes_free(&value);
	aml_bytes_free(&object);
	aml_bytes_init(&value);
	aml_gen_integer(&value,0);
	aml_gen_return(&body,&value);
	aml_bytes_free(&value);
	aml_gen_method(device,UCSI_NOTIFY_METHOD,1,false,&body);
	aml_bytes_free(&body);
}

static void ucsi_add_transfer_method(aml_bytes*device,const char*name,bool write){
	aml_bytes body,value;
	aml_bytes_init(&body);
	if(write){
		ucsi_store_name(&body,"CTRL","BCTL");
		ucsi_store_name(&body,"MSGO","BMGO");
		ucsi_store_name(&body,UCSI_DEVICE_BUFFER,UCSI_ABD_PATH);
	}else{
		ucsi_store_name(&body,UCSI_ABD_PATH,UCSI_DEVICE_BUFFER);
		ucsi_store_name(&body,"BVER","VERS");
		ucsi_store_name(&body,"BCCI","CCI_");
		ucsi_store_name(&body,"BMGI","MSGI");
	}
	aml_bytes_init(&value);
	aml_gen_integer(&value,0);
	aml_gen_return(&body,&value);
	aml_bytes_free(&value);
	aml_gen_method(device,name,0,false,&body);
	aml_bytes_free(&body);
}

static bool ucsi_reserve_mailbox(acpi_dt_context*context,uint64_t*mailbox){
	int error=context->services.reserve_page?context->services.reserve_page(context->services.context,mailbox):ENOSYS;
	if(!error&&*mailbox>UINT32_MAX)error=ERANGE;
	if(error)acpi_dt_warn("no mailbox page for %s: %d",UCSI_DEVICE_NAME,error);
	return !error;
}

static void ucsi_add(aml_bytes*scope,uint64_t mailbox){
	static const aml_dsm_function functions[]={
		{.function=0,.kind=AML_DSM_RETURN_BUFFER,.bytes=ucsi_dsm_functions,.size=sizeof(ucsi_dsm_functions)},
		{.function=1,.kind=AML_DSM_RETURN_METHOD,.method=UCSI_WRITE_METHOD},
		{.function=2,.kind=AML_DSM_RETURN_METHOD,.method=UCSI_READ_METHOD},
		{.function=3,.kind=AML_DSM_RETURN_INTEGER,.value=0},
		{.function=4,.kind=AML_DSM_RETURN_INTEGER,.value=1},
	};
	aml_bytes device,connector,resources;
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",UCSI_HID);
	aml_gen_name_string8(&device,"_CID",UCSI_CID);
	aml_gen_name_integer(&device,"_UID",0);
	dsdt_add_dependency(&device,UCSI_DEPENDENCY);
	pmic_glink_add_link_gated_status(&device,UCSI_LOADED_PATH);
	aml_bytes_init(&connector);
	aml_gen_name_integer(&connector,"_ADR",0);
#if defined(CONFIG_USB_DWC3)
	usb_add_port_capabilities(&connector);
#endif
	aml_gen_device(&device,UCSI_CONNECTOR_NAME,&connector);
	aml_bytes_free(&connector);
	aml_bytes_init(&resources);
	aml_gen_rd_memory32_fixed(&resources,true,(uint32_t)mailbox,UCSI_MAILBOX_SIZE);
	aml_gen_current_resources(&device,&resources);
	aml_bytes_free(&resources);
	aml_gen_operation_region(&device,UCSI_MAILBOX_REGION,0,mailbox,UCSI_MAILBOX_SIZE);
	aml_gen_field_units(&device,UCSI_MAILBOX_REGION,AML_FIELD_ACCESS_BYTE,ucsi_mailbox,ARRAY_SIZE(ucsi_mailbox));
	ucsi_add_transfer_buffer(&device,UCSI_DEVICE_BUFFER);
	ucsi_add_transfer_method(&device,UCSI_WRITE_METHOD,true);
	ucsi_add_transfer_method(&device,UCSI_READ_METHOD,false);
	aml_gen_dsm(&device,UCSI_DSM_UUID,functions,ARRAY_SIZE(functions));
	aml_gen_name_integer(scope,UCSI_LOADED_NAME,0);
	aml_gen_device(scope,UCSI_DEVICE_NAME,&device);
	aml_bytes_free(&device);
	acpi_dt_info("%s is %s, mailbox 0x%llx",UCSI_DEVICE_NAME,UCSI_HID,(unsigned long long)mailbox);
}

static const uint8_t pmgk_ports[]={0x03,0x04,0x06};

static const char*const pmgk_dependencies[]={"\\_SB.GLNK","\\_SB.ABD"};

static bool pmic_glink_add_i2c_device(aml_bytes*resources,acpi_dt_context*context,int node,const char**dependencies,size_t*count){
	uint64_t address,speed;
	size_t i;
	int bus=acpi_dt_parent(context->fdt,node);
	const char*path=acpi_namespace_lookup(&context->namespace,bus);
	if(!path||acpi_dt_get_integer(context->fdt,node,"reg",&address)||address>UINT16_MAX)return false;
	if(acpi_dt_get_integer(context->fdt,bus,"clock-frequency",&speed)||!speed||speed>UINT32_MAX)speed=MCA_DEFAULT_SPEED;
	aml_gen_rd_i2c(resources,(uint16_t)address,(uint32_t)speed,path);
	for(i=0;i<*count;i++)if(!strcmp(dependencies[i],path))break;
	if(i==*count&&*count<PMGK_MAX_DEPS)dependencies[(*count)++]=path;
	acpi_dt_info("%s 0x%llx on %s",fdt_get_name(context->fdt,node,NULL),(unsigned long long)address,path);
	return true;
}

/* The first enabled node of any listed compatible, or -1. */
static int mca_find_pump(acpi_dt_context*context,const char*const*compatibles,size_t count){
	for(size_t i=0;i<count;i++)
		for(int node=acpi_dt_next_compatible(context->fdt,-1,compatibles[i]);node>=0;
			node=acpi_dt_next_compatible(context->fdt,node,compatibles[i]))
			if(acpi_dt_is_enabled(context->fdt,node))return node;
	return -1;
}

/* The gauge sharing the pump's bus is the primary one. */
static size_t pmic_glink_find_gauges(acpi_dt_context*context,int*gauges,int*pump){
	size_t gauge_count=0;
	*pump=mca_find_pump(context,mca_supported_pumps,ARRAY_SIZE(mca_supported_pumps));
	for(
		int node=acpi_dt_next_compatible(context->fdt,-1,MCA_GAUGE_COMPATIBLE);node>=0&&gauge_count<MCA_MAX_GAUGES;
		node=acpi_dt_next_compatible(context->fdt,node,MCA_GAUGE_COMPATIBLE)
	)if(acpi_dt_is_enabled(context->fdt,node))gauges[gauge_count++]=node;
	if(gauge_count>1&&*pump>=0&&acpi_dt_parent(context->fdt,gauges[1])==acpi_dt_parent(context->fdt,*pump)){
		int swap=gauges[0];
		gauges[0]=gauges[1];
		gauges[1]=swap;
	}
	return gauge_count;
}

static void pmic_glink_add_gauges(aml_bytes*scope,acpi_dt_context*context){
	int gauges[MCA_MAX_GAUGES],pump;
	const char*dependencies[PMGK_MAX_DEPS];
	aml_bytes device,resources;
	char name[5];
	size_t gauge_count=pmic_glink_find_gauges(context,gauges,&pump);
	for(size_t i=0;i<gauge_count;i++){
		size_t count=0;
		aml_bytes_init(&resources);
		if(!pmic_glink_add_i2c_device(&resources,context,gauges[i],dependencies,&count)){
			aml_bytes_free(&resources);
			continue;
		}
		snprintf(name,sizeof(name),"%s%u",GAUGE_DEVICE_PREFIX,(unsigned)i);
		aml_bytes_init(&device);
		aml_gen_name_string8(&device,"_HID",GAUGE_HID);
		aml_gen_name_integer(&device,"_UID",i);
		aml_gen_name_integer(&device,"_STA",GAUGE_STA);
		dsdt_add_dependencies(&device,dependencies,count);
		aml_gen_current_resources(&device,&resources);
		dsdt_add_tree_path(&device,context->fdt,gauges[i]);
		aml_gen_device(scope,name,&device);
		acpi_dt_info("%s is %s for %s",name,GAUGE_HID,fdt_get_name(context->fdt,gauges[i],NULL));
		aml_bytes_free(&device);
		aml_bytes_free(&resources);
	}
}

/* *buck_only: no supported pump went into the resources. */
static bool pmic_glink_add_mca_resources(aml_bytes*resources,acpi_dt_context*context,const char**dependencies,size_t*count,
	bool*buck_only){
	int gauges[MCA_MAX_GAUGES],pump;
	*buck_only=false;
	if(!pmic_glink_find_gauges(context,gauges,&pump))return false;
	if(pump>=0&&!pmic_glink_add_i2c_device(resources,context,pump,dependencies,count)){
		acpi_dt_warn("%s is not on a published bus",fdt_get_name(context->fdt,pump,NULL));
		pump=-1;
	}
	if(pump<0){
		int other=mca_find_pump(context,mca_other_pumps,ARRAY_SIZE(mca_other_pumps));
		*buck_only=true;
		acpi_dt_info("%s: charge pump %s not supported, %s",PMGK_DEVICE_NAME,
			other>=0?fdt_get_name(context->fdt,other,NULL):"absent or",MCA_MODE_BUCK_ONLY);
	}
	return true;
}

/* _DSD { Device Properties UUID, { { "qcom,mca-mode", "buck-only" } } } */
static void pmic_glink_add_buck_only(aml_bytes*device){
	aml_bytes properties,pair;
	aml_bytes_init(&pair);
	aml_gen_string(&pair,MCA_MODE_PROPERTY);
	aml_gen_string(&pair,MCA_MODE_BUCK_ONLY);
	aml_bytes_init(&properties);
	aml_gen_package(&properties,2,&pair);
	dsdt_add_properties(device,&properties,1);
	aml_bytes_free(&properties);
	aml_bytes_free(&pair);
}

static void pmic_glink_add_ports(aml_bytes*device){
	aml_bytes body,value;
	aml_bytes_init(&body);
	aml_bytes_init(&value);
	aml_gen_buffer(&value,pmgk_ports,sizeof(pmgk_ports));
	aml_gen_return(&body,&value);
	aml_gen_method(device,PMGK_PORT_METHOD,0,false,&body);
	aml_bytes_free(&value);
	aml_bytes_free(&body);
}

static void pmic_glink_add_link_state(aml_bytes*device,const char*waiter,const char*second){
	aml_bytes body,arg,link,battery,other,check,zero;
	aml_bytes_init(&body);
	aml_bytes_init(&arg);
	aml_bytes_init(&link);
	aml_bytes_init(&battery);
	aml_bytes_init(&other);
	aml_bytes_init(&check);
	aml_bytes_init(&zero);
	aml_gen_arg(&arg,0);
	aml_gen_name_ref(&link,PMGK_LINK_PATH);
	aml_gen_name_ref(&battery,waiter);
	aml_gen_integer(&check,ACPI_DEVICE_CHECK);
	aml_gen_integer(&zero,0);
	aml_gen_store(&body,&arg,&link);
	aml_gen_notify(&body,&battery,&check);
	if(second){
		aml_gen_name_ref(&other,second);
		aml_gen_notify(&body,&other,&check);
	}
	aml_bytes_free(&other);
	aml_gen_return(&body,&zero);
	aml_gen_method(device,PMGK_LINK_METHOD,1,false,&body);
	aml_bytes_free(&zero);
	aml_bytes_free(&check);
	aml_bytes_free(&battery);
	aml_bytes_free(&link);
	aml_bytes_free(&arg);
	aml_bytes_free(&body);
}

static int pmic_glink_node;

static bool pmic_glink_has_child(const void*fdt,int node,const char*compatible){
	int child;
	fdt_for_each_subnode(child,fdt,node)
		if(acpi_dt_is_compatible(fdt,child,compatible)&&acpi_dt_is_enabled(fdt,child))return true;
	return false;
}

/* PMGK hands each pin assignment notification to UCS0, which reads it back and acknowledges through PMGK. */
static void altmode_add_pmic_glink_part(aml_bytes*device){
	aml_bytes body,source,target,value;
	aml_bytes_init(&body);
	aml_bytes_init(&source);
	aml_bytes_init(&target);
	aml_gen_arg(&source,0);
	aml_gen_name_ref(&target,ALTMODE_BUFFER_PATH);
	aml_gen_store(&body,&source,&target);
	aml_bytes_free(&target);
	aml_bytes_free(&source);
	aml_bytes_init(&target);
	aml_bytes_init(&value);
	aml_gen_name_ref(&target,ALTMODE_PATH);
	aml_gen_integer(&value,ALTMODE_CHANGED);
	aml_gen_notify(&body,&target,&value);
	aml_bytes_free(&value);
	aml_bytes_free(&target);
	aml_bytes_init(&value);
	aml_gen_integer(&value,0);
	aml_gen_return(&body,&value);
	aml_bytes_free(&value);
	aml_gen_method(device,ALTMODE_NOTIFY_METHOD,1,false,&body);
	aml_bytes_free(&body);
}

static void altmode_add(aml_bytes*scope){
	aml_bytes device,body,value,target;
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",ALTMODE_HID);
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",0x0f);
	dsdt_add_dependency(&device,UCSI_DEPENDENCY);
	aml_bytes_init(&value);
	aml_gen_sized_buffer(&value,ALTMODE_BUFFER_SIZE);
	aml_gen_name_bytes(&device,ALTMODE_BUFFER,&value);
	aml_bytes_free(&value);
	aml_bytes_init(&body);
	aml_bytes_init(&value);
	aml_gen_name_ref(&value,ALTMODE_BUFFER);
	aml_gen_return(&body,&value);
	aml_bytes_free(&value);
	aml_gen_method(&device,ALTMODE_READ_METHOD,0,false,&body);
	aml_bytes_free(&body);
	aml_bytes_init(&body);
	aml_bytes_init(&target);
	aml_bytes_init(&value);
	aml_gen_name_ref(&target,UCSI_DEPENDENCY);
	aml_gen_arg(&value,0);
	aml_gen_notify(&body,&target,&value);
	aml_bytes_free(&value);
	aml_bytes_init(&value);
	aml_gen_integer(&value,0);
	aml_gen_return(&body,&value);
	aml_bytes_free(&value);
	aml_bytes_free(&target);
	aml_gen_method(&device,ALTMODE_ACK_METHOD,1,false,&body);
	aml_bytes_free(&body);
	aml_gen_device(scope,ALTMODE_DEVICE_NAME,&device);
	aml_bytes_free(&device);
	acpi_dt_info("%s is %s",ALTMODE_DEVICE_NAME,ALTMODE_HID);
}

static void pmic_glink_begin(aml_bytes*scope,acpi_dt_context*context){
	pmic_glink_node=-1;
}

/* Published once the walk is done: its chargers and gauges sit on I2C buses a vendor tree may list later. */
static void pmic_glink_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	if(!index)pmic_glink_node=node;
}

static void pmic_glink_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_bytes device,resources;
	const char*dependencies[PMGK_MAX_DEPS];
	size_t count;
	bool gauges=false,buck_only=false,ucsi,altmode;
	uint64_t mailbox=0;
	int node=pmic_glink_node;
	if(node<0)return;
	ucsi=pmic_glink_has_child(context->fdt,node,UCSI_GLINK_COMPATIBLE);
	altmode=pmic_glink_has_child(context->fdt,node,ALTMODE_GLINK_COMPATIBLE);
	for(count=0;count<ARRAY_SIZE(pmgk_dependencies);count++)dependencies[count]=pmgk_dependencies[count];
	aml_bytes_init(&resources);
	if(acpi_dt_is_compatible(context->fdt,node,MCA_COMPATIBLE)){
		gauges=pmic_glink_add_mca_resources(&resources,context,dependencies,&count,&buck_only);
		if(!gauges)acpi_dt_warn("%s has no published fuel gauge; charging stays with firmware",fdt_get_name(context->fdt,node,NULL));
	}
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",PMGK_HID);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	aml_gen_name_integer(&device,"_STA",PMGK_STA);
	aml_gen_name_integer(&device,PMGK_LINK_NAME,0);
	dsdt_add_dependencies(&device,dependencies,count);
	if(resources.size)aml_gen_current_resources(&device,&resources);
	aml_bytes_free(&resources);
	if(gauges&&buck_only)pmic_glink_add_buck_only(&device);
	pmic_glink_add_ports(&device);
	ucsi=(ucsi||gauges)&&ucsi_reserve_mailbox(context,&mailbox);
	pmic_glink_add_link_state(&device,gauges&&ucsi?UCSI_PATH:PMBM_PATH,!gauges&&ucsi?UCSI_PATH:NULL);
	if(ucsi)ucsi_add_pmic_glink_part(&device);
	if(altmode)altmode_add_pmic_glink_part(&device);
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,PMGK_DEVICE_NAME,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,PMGK_DEVICE_NAME);
	aml_bytes_free(&device);
	aml_gen_name_integer(scope,PMBM_LOADED_NAME,0);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",PMBM_HID);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	dsdt_add_dependency(&device,PMBM_DEPENDENCY);
	if(gauges)aml_gen_name_integer(&device,"_STA",PMBM_STA_ABSENT);
	else pmic_glink_add_link_gated_status(&device,PMBM_LOADED_PATH);
	aml_gen_device(scope,PMBM_DEVICE_NAME,&device);
	aml_bytes_free(&device);
	if(gauges)pmic_glink_add_gauges(scope,context);
	if(ucsi)ucsi_add(scope,mailbox);
	if(altmode)altmode_add(scope);
	acpi_dt_info(
		"%s is %s, %s is %s (%s)",PMGK_DEVICE_NAME,PMGK_HID,PMBM_DEVICE_NAME,PMBM_HID,
		fdt_get_name(context->fdt,node,NULL)
	);
}


const driver_acpi_ops qcom_pmic_glink_acpi={
	.dt_order=ACPI_DT_PMIC_GLINK,
	.dt_begin=pmic_glink_begin,
	.dt_describe=pmic_glink_add,
	.dt_end=pmic_glink_end,
};
